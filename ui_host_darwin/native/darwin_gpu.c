// Single-TU macOS Metal GPU renderer + NSEvent pump waker (`thread: Any` per FFI-7).
// Strictly FFI-3 compliant for aarch64-apple-darwin:
// - Pure C + objc_msgSend + MTLCreateSystemDefaultDevice (zero selector stubs, zero __objc_classlist).
// - Explicit objc_autoreleasePoolPush / Pop on every call.
// - Draws the 128-byte uber-quad Instance stream + RGBA32Uint OutlineStore texels with Hirsel shaders:
//   an early-Z opaque pre-pass, then a premultiplied alpha pass over a Depth32Float buffer.
// - KIND_BACKDROP_BLUR and KIND_LAYER / KIND_LAYER_END split the stream into batches, with the
//   Hirsel post passes between them, the way ui_host_linux does it in Vulkan.
// - The shader is compiled at start-up from the copy build.sh embeds (uber_metal_src.h), unless the
//   caller supplies a precompiled metallib.

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../native/instance_runs.h"
#include "../../hosts/frame_trace.h"
#include "hdarg_abi.h"
#include "uber_metal_src.h"

HIRSEL_ABI_TEXT

typedef void *id;
typedef void *Class;
typedef void *SEL;
typedef signed char BOOL;
typedef double CGFloat;
typedef struct { CGFloat width; CGFloat height; } CGSize;
typedef struct { CGFloat x; CGFloat y; } CGPoint;
typedef struct { uint64_t location, length; } NSRange;
typedef struct { double red; double green; double blue; double alpha; } MTLClearColor;
typedef struct { struct { uint64_t x, y, z; } origin; struct { uint64_t width, height, depth; } size; } MTLRegion;

extern Class objc_getClass(const char *name);
extern SEL sel_registerName(const char *name);
extern id objc_msgSend(id self, SEL op, ...);
extern void *objc_autoreleasePoolPush(void);
extern void objc_autoreleasePoolPop(void *pool);
extern id MTLCreateSystemDefaultDevice(void);
extern void *dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);
extern void dispatch_release(void *object);
extern void *dispatch_semaphore_create(intptr_t value);
extern intptr_t dispatch_semaphore_wait(void *semaphore, uint64_t timeout);
extern intptr_t dispatch_semaphore_signal(void *semaphore);

#define MSG0(ret, obj, sel) ((ret (*)(id, SEL))(void *)objc_msgSend)((obj), (sel))
#define MSG1(ret, obj, sel, t1, a1) ((ret (*)(id, SEL, t1))(void *)objc_msgSend)((obj), (sel), (a1))
#define MSG2(ret, obj, sel, t1, a1, t2, a2) ((ret (*)(id, SEL, t1, t2))(void *)objc_msgSend)((obj), (sel), (a1), (a2))
#define MSG3(ret, obj, sel, t1, a1, t2, a2, t3, a3) ((ret (*)(id, SEL, t1, t2, t3))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3))
#define MSG4(ret, obj, sel, t1, a1, t2, a2, t3, a3, t4, a4) ((ret (*)(id, SEL, t1, t2, t3, t4))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3), (a4))
#define MSG5(ret, obj, sel, t1, a1, t2, a2, t3, a3, t4, a4, t5, a5) ((ret (*)(id, SEL, t1, t2, t3, t4, t5))(void *)objc_msgSend)((obj), (sel), (a1), (a2), (a3), (a4), (a5))
#define SEL_(name) sel_registerName(name)
// ui_core.scene kinds that are not drawn as uber quads.
#define KIND_LAYER 8u
#define KIND_LAYER_END 9u
#define KIND_BACKDROP_BLUR 11u
#define MAX_LAYER_DEPTH 4u
#include "../../native/backdrop.h"

enum {
    PIXEL_BGRA8_UNORM = 80,
    PIXEL_DEPTH32_FLOAT = 252,
    LOAD_LOAD = 1,
    LOAD_CLEAR = 2,
    STORE_DONT_CARE = 0,
    STORE_STORE = 1,
    COMPARE_LESS_EQUAL = 3,
    BLEND_ONE = 1,
    BLEND_ONE_MINUS_SRC_ALPHA = 5,
    PRIMITIVE_TRIANGLE_STRIP = 4,
    TEXTURE_USAGE_SHADER_READ = 1,
    SAMPLER_FILTER_NEAREST = 0,
    SAMPLER_FILTER_LINEAR = 1,
    TEXTURE_USAGE_RENDER_TARGET = 4,
    STORAGE_PRIVATE = 2,
    STORAGE_MEMORYLESS = 3,
    GPU_FAMILY_APPLE2 = 1002,
};

typedef struct {
    uint32_t src, taps;
    float src_w, src_h;
    float rect[4];
    float radii[4];
    float clip[4];
    float origin_x, origin_y;
    float scale, opacity;
    uint32_t mode, radius, clip_flags;
} PostParams;

_Static_assert(sizeof(PostParams) == 92, "post.metal.json push layout");
typedef struct { uint64_t x, y, w, h; } Scissor;

#define FRAME_SLOTS 8u
typedef struct {
    uint32_t instances, outlines, images;
    float viewport_w, viewport_h, scale_factor;
    uint32_t reverse_base;
    uint32_t posters, sampler, planes[FRAME_SLOTS * 2];
} Globals;

_Static_assert(offsetof(Globals, reverse_base) == 24, "fs_scene push layout");
_Static_assert(offsetof(Globals, posters) == 28, "vs_scene and vs_opaque push layout");
_Static_assert(sizeof(Globals) == 100, "fs_frames push layout");

// The results of hdarg_submit_frame. A frame that is not shown is presented again by the host.
enum { SHOWN = 0, NOT_SHOWN = 1, FAILED = -1 };

#define FRAMES_IN_FLIGHT 3u
#define MAX_FAILED_FRAMES 8u

// One copy of the instance stream per frame the GPU may still be reading. A command buffer's
// completion handler can outlive the window, so it holds this and never the DarwinGpuState.
typedef struct {
    id buf;
    uint32_t *words;
    uint64_t capacity; // in words, as is held
    uint64_t held;
    atomic_uint busy;
} FrameCopy;

typedef struct {
    atomic_uint refs;
    atomic_uint failed; // command buffers in a row that ended in an error
    atomic_uint lost;   // one ended in an error since the host last asked
    void *idle;         // counts the copies no frame is using
    FrameCopy copies[FRAMES_IN_FLIGHT];
} FrameCopies;

// Outlines or image pixels. Words the GPU may be reading are never written again: a store grows
// by writing behind them, and moves to a new buffer when it is full or its contents are replaced.
typedef struct {
    id buf;
    uint64_t capacity; // in words, as is held
    uint64_t held;
} WordStore;

typedef struct DirectFrame DirectFrame;

typedef struct DarwinGpuState {
    struct DarwinGpuState *next;
    _Atomic(void *) pending;
    atomic_uint refs;
    atomic_uint uses_frames;
    DirectFrame *frames[FRAME_SLOTS];
    id pipe_frames;
    id frame_sampler;
    void *frame_cache;
    id device;
    id queue;
    id offscreen_tex;
    id offscreen_cmd;
    id layer;
    id library;
    id pipe_opaque;
    id pipe_alpha;
    id depth_opaque;
    id depth_alpha;
    id depth_tex;
    uint64_t depth_w;
    uint64_t depth_h;
    id pipe_post_copy;
    id pipe_post_blend;
    id post_sampler;
    Backdrop *panels;
    id *crops;
    uint64_t panel_count;
    id post_tex[MAX_LAYER_DEPTH];
    uint32_t post_count;
    uint64_t post_w;
    uint64_t post_h;
    FrameCopies *frames_out;
    WordStore outlines;
    WordStore images;
    uint64_t uploaded_bytes;
    // Allocation in points. The view and hit tests keep their exact size.
    uint32_t width;
    uint32_t height;
    float scale;
    FrameTrace *trace;
} DarwinGpuState;

// Only transaction frames cross to the window pump. Keep the pending drawable
// with its GPU, keyed by layer, so a resize in one window cannot present another.
// The short registry lock protects lifetime, never a Metal or AppKit call.
static atomic_flag layers_lock = ATOMIC_FLAG_INIT;
static DarwinGpuState *layers;

static void lock_layers(void) {
    while (atomic_flag_test_and_set_explicit(&layers_lock, memory_order_acquire)) {}
}

static void unlock_layers(void) {
    atomic_flag_clear_explicit(&layers_lock, memory_order_release);
}

__attribute__((visibility("hidden"))) void *hdarg_take_pending_drawable(void *layer) {
    void *drawable = NULL;
    lock_layers();
    for (DarwinGpuState *st = layers; st; st = st->next) {
        if (st->layer == layer) {
            drawable = atomic_exchange(&st->pending, NULL);
            break;
        }
    }
    unlock_layers();
    return drawable;
}

static id ns_string(const char *utf8) {
    return MSG1(id, (id)objc_getClass("NSString"), SEL_("stringWithUTF8String:"), const char *, utf8);
}

static void report(const char *what, id err) {
    const char *why = "unknown error";
    if (err) {
        id desc = MSG0(id, err, SEL_("localizedDescription"));
        if (desc) why = MSG0(const char *, desc, SEL_("UTF8String"));
    }
    fprintf(stderr, "ui_host_darwin: %s: %s\n", what, why);
}

static void release(id *obj) {
    if (*obj) MSG0(void, *obj, SEL_("release"));
    *obj = NULL;
}

static id make_pipeline(DarwinGpuState *st, const char *vs, const char *fs, BOOL blend, BOOL depth) {
    id vfn = MSG1(id, st->library, SEL_("newFunctionWithName:"), id, ns_string(vs));
    id ffn = MSG1(id, st->library, SEL_("newFunctionWithName:"), id, ns_string(fs));
    id pipe = NULL;
    if (vfn && ffn) {
        id desc = MSG0(id, MSG0(id, (id)objc_getClass("MTLRenderPipelineDescriptor"), SEL_("alloc")), SEL_("init"));
        MSG1(void, desc, SEL_("setVertexFunction:"), id, vfn);
        MSG1(void, desc, SEL_("setFragmentFunction:"), id, ffn);
        if (depth) {
            MSG1(void, desc, SEL_("setDepthAttachmentPixelFormat:"), uint64_t, (uint64_t)PIXEL_DEPTH32_FLOAT);
        }
        id att = MSG1(id, MSG0(id, desc, SEL_("colorAttachments")), SEL_("objectAtIndexedSubscript:"), uint64_t, 0ull);
        MSG1(void, att, SEL_("setPixelFormat:"), uint64_t, (uint64_t)PIXEL_BGRA8_UNORM);
        if (blend) {
            // Instance colours and layer contents are premultiplied.
            MSG1(void, att, SEL_("setBlendingEnabled:"), BOOL, 1);
            MSG1(void, att, SEL_("setSourceRGBBlendFactor:"), uint64_t, (uint64_t)BLEND_ONE);
            MSG1(void, att, SEL_("setSourceAlphaBlendFactor:"), uint64_t, (uint64_t)BLEND_ONE);
            MSG1(void, att, SEL_("setDestinationRGBBlendFactor:"), uint64_t, (uint64_t)BLEND_ONE_MINUS_SRC_ALPHA);
            MSG1(void, att, SEL_("setDestinationAlphaBlendFactor:"), uint64_t, (uint64_t)BLEND_ONE_MINUS_SRC_ALPHA);
        }
        id err = NULL;
        pipe = MSG2(id, st->device, SEL_("newRenderPipelineStateWithDescriptor:error:"), id, desc, id *, &err);
        if (!pipe) report(vs, err);
        MSG0(void, desc, SEL_("release"));
    } else {
        fprintf(stderr, "ui_host_darwin: shader function %s or %s is missing\n", vs, fs);
    }
    if (vfn) MSG0(void, vfn, SEL_("release"));
    if (ffn) MSG0(void, ffn, SEL_("release"));
    return pipe;
}

static id make_depth_state(DarwinGpuState *st, uint64_t compare, BOOL write) {
    id desc = MSG0(id, MSG0(id, (id)objc_getClass("MTLDepthStencilDescriptor"), SEL_("alloc")), SEL_("init"));
    MSG1(void, desc, SEL_("setDepthCompareFunction:"), uint64_t, compare);
    MSG1(void, desc, SEL_("setDepthWriteEnabled:"), BOOL, write);
    id state = MSG1(id, st->device, SEL_("newDepthStencilStateWithDescriptor:"), id, desc);
    MSG0(void, desc, SEL_("release"));
    return state;
}

static id make_sampler(DarwinGpuState *st, uint64_t filter) {
    id desc = MSG0(id, MSG0(id, (id)objc_getClass("MTLSamplerDescriptor"), SEL_("alloc")), SEL_("init"));
    MSG1(void, desc, SEL_("setMinFilter:"), uint64_t, filter);
    MSG1(void, desc, SEL_("setMagFilter:"), uint64_t, filter);
    id sampler = MSG1(id, st->device, SEL_("newSamplerStateWithDescriptor:"), id, desc);
    MSG0(void, desc, SEL_("release"));
    return sampler;
}

static void build_pipelines(DarwinGpuState *st, const uint8_t *metallib_ptr, uint64_t metallib_len) {
    id err = NULL;
    if (metallib_ptr && metallib_len > 0u) {
        void *dd = dispatch_data_create(metallib_ptr, (size_t)metallib_len, NULL, NULL);
        if (dd) {
            st->library = MSG2(id, st->device, SEL_("newLibraryWithData:error:"), void *, dd, id *, &err);
            dispatch_release(dd);
        }
        if (!st->library) report("metallib", err);
    } else {
        st->library = MSG3(id, st->device, SEL_("newLibraryWithSource:options:error:"),
                           id, ns_string((const char *)UBER_METAL_SRC), id, NULL, id *, &err);
        if (!st->library) report("embedded Metal shaders", err);
    }
    if (!st->library) return;
    st->pipe_opaque = make_pipeline(st, "vs_opaque", "fs_opaque", 0, 1);
    st->pipe_alpha = make_pipeline(st, "vs_scene", "fs_scene", 1, 1);
    // The post passes are optional: without them blur and layer markers are skipped.
    st->pipe_post_copy = make_pipeline(st, "vs_main", "fs_main", 0, 0);
    st->pipe_post_blend = make_pipeline(st, "vs_main", "fs_main", 1, 0);
    st->post_sampler = make_sampler(st, SAMPLER_FILTER_NEAREST);
    st->depth_opaque = make_depth_state(st, COMPARE_LESS_EQUAL, 1);
    st->depth_alpha = make_depth_state(st, COMPARE_LESS_EQUAL, 0);
    if (!st->pipe_alpha || !st->depth_opaque || !st->depth_alpha) release(&st->pipe_opaque);
}

static void set_drawable_size(DarwinGpuState *st) {
    if (!st->layer) return;
    CGSize sz = { (CGFloat)st->width * st->scale, (CGFloat)st->height * st->scale };
    MSG1(void, st->layer, SEL_("setDrawableSize:"), CGSize, sz);
}

// Changing drawableSize on every AppKit notification retires the previous
// drawable before Metal can show it. Keep a top-left anchored surface during
// tracking. Grow in modest increments and release slack on large shrinks.
static uint32_t tracking_extent(uint32_t current, uint32_t needed, float scale) {
    uint32_t slack = needed / 4u;
    if (slack > 256u) slack = 256u;
    if (current >= needed && current - needed <= slack) return current;
    uint32_t extra = slack / 2u;
    if (needed > UINT32_MAX - extra || (needed + extra) * scale > 16384.0f) return needed;
    return needed + extra;
}

static void fit_drawable(DarwinGpuState *st, uint32_t w, uint32_t h, float scale, BOOL tracking) {
    if (tracking && scale == st->scale) {
        w = tracking_extent(st->width, w, scale);
        h = tracking_extent(st->height, h, scale);
    }
    if (st->width == w && st->height == h && st->scale == scale) return;
    st->width = w;
    st->height = h;
    st->scale = scale;
    set_drawable_size(st);
}

static id make_color_texture(DarwinGpuState *st, uint64_t w, uint64_t h) {
    id desc = MSG4(id, (id)objc_getClass("MTLTextureDescriptor"),
                   SEL_("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"),
                   uint64_t, (uint64_t)PIXEL_BGRA8_UNORM, uint64_t, w, uint64_t, h, BOOL, 0);
    MSG1(void, desc, SEL_("setUsage:"), uint64_t, (uint64_t)(TEXTURE_USAGE_SHADER_READ | TEXTURE_USAGE_RENDER_TARGET));
    MSG1(void, desc, SEL_("setStorageMode:"), uint64_t, (uint64_t)STORAGE_PRIVATE);
    return MSG1(id, st->device, SEL_("newTextureWithDescriptor:"), id, desc);
}

static void release_post_targets(DarwinGpuState *st) {
    while (st->post_count) release(&st->post_tex[--st->post_count]);
    for (uint64_t i = 0; i < st->panel_count; ++i) release(&st->crops[i]);
    free_backdrops(st->panels, st->panel_count);
    free(st->crops);
    st->crops = NULL;
    st->panels = NULL;
    st->panel_count = 0;
}

// A command buffer retains the textures it uses, including across resize.
static BOOL ensure_post_targets(DarwinGpuState *st, id color_tex, const uint32_t *words,
                                uint64_t count, float scale) {
    uint64_t n;
    uint32_t needed = post_counts(words, count, &n);
    if (!needed && !n) {
        release_post_targets(st);
        return 1;
    }
    uint64_t w = MSG0(uint64_t, color_tex, SEL_("width"));
    uint64_t h = MSG0(uint64_t, color_tex, SEL_("height"));
    if (st->post_w != w || st->post_h != h || st->panel_count != n) {
        release_post_targets(st);
        st->post_w = w;
        st->post_h = h;
        if (n) {
            st->panels = calloc(n, sizeof(*st->panels));
            st->crops = calloc(n, sizeof(*st->crops));
            if (!st->panels || !st->crops) {
                release_post_targets(st);
                return 0;
            }
            st->panel_count = n;
        }
    }
    for (uint64_t i = 0, j = 0; j < n; ++i) {
        const uint32_t *record = words + i * 32;
        if (record[17] != KIND_BACKDROP_BLUR) continue;
        BlurBox a = st->panels[j].box, b = blur_box(record, scale, w, h);
        if (a.w != b.w || a.sh != b.sh) {
            st->panels[j].valid = 0;
            release(&st->crops[j]);
            if (b.w && !(st->crops[j] = make_color_texture(st, b.w, b.sh))) {
                release_post_targets(st);
                return 0;
            }
        }
        st->panels[j++].box = b;
    }
    while (st->post_count > needed) release(&st->post_tex[--st->post_count]);
    while (st->post_count < needed) {
        id tex = make_color_texture(st, w, h);
        if (!tex) {
            release_post_targets(st);
            return 0;
        }
        st->post_tex[st->post_count++] = tex;
    }
    return 1;
}

#include "darwin_textures.h"

typedef struct {
    id instances;
    id outlines;
    id images;
    BOOL has_frames;
    FrameBindings frames;
} FrameBuffers;

// One render pass over instances [base, base + count) into `target`: the early-Z opaque
// pre-pass, then the premultiplied alpha pass in instance order. Depth starts fresh in every
// pass; the passes themselves run in stream order.
static void encode_batch(
    DarwinGpuState *st, id cmd, id target, id depth_tex,
    BOOL clear_first, MTLClearColor clear,
    Globals *g, const FrameBuffers *bufs,
    uint64_t base, uint64_t count)
{
    id pass = MSG0(id, (id)objc_getClass("MTLRenderPassDescriptor"), SEL_("renderPassDescriptor"));
    id color = MSG1(id, MSG0(id, pass, SEL_("colorAttachments")), SEL_("objectAtIndexedSubscript:"), uint64_t, 0ull);
    MSG1(void, color, SEL_("setTexture:"), id, target);
    MSG1(void, color, SEL_("setLoadAction:"), uint64_t, (uint64_t)(clear_first ? LOAD_CLEAR : LOAD_LOAD));
    MSG1(void, color, SEL_("setStoreAction:"), uint64_t, (uint64_t)STORE_STORE);
    MSG1(void, color, SEL_("setClearColor:"), MTLClearColor, clear);
    id depth = MSG0(id, pass, SEL_("depthAttachment"));
    MSG1(void, depth, SEL_("setTexture:"), id, depth_tex);
    MSG1(void, depth, SEL_("setLoadAction:"), uint64_t, (uint64_t)LOAD_CLEAR);
    MSG1(void, depth, SEL_("setStoreAction:"), uint64_t, (uint64_t)STORE_DONT_CARE);
    MSG1(void, depth, SEL_("setClearDepth:"), double, 1.0);

    id enc = MSG1(id, cmd, SEL_("renderCommandEncoderWithDescriptor:"), id, pass);
    if (!enc) return;
    if (count > 0u && bufs->instances && bufs->outlines && bufs->images) {
        g->reverse_base = (uint32_t)(base + base + count - 1u);
        MSG3(void, enc, SEL_("setVertexBytes:length:atIndex:"), const void *, g, size_t, offsetof(Globals, posters), uint64_t, 0ull);
        MSG3(void, enc, SEL_("setVertexBuffer:offset:atIndex:"), id, bufs->instances, uint64_t, 0ull, uint64_t, 1ull);
        MSG3(void, enc, SEL_("setFragmentBuffer:offset:atIndex:"), id, bufs->instances, uint64_t, 0ull, uint64_t, 1ull);
        MSG3(void, enc, SEL_("setFragmentBuffer:offset:atIndex:"), id, bufs->outlines, uint64_t, 0ull, uint64_t, 2ull);
        MSG3(void, enc, SEL_("setFragmentBuffer:offset:atIndex:"), id, bufs->images, uint64_t, 0ull, uint64_t, 3ull);

        MSG1(void, enc, SEL_("setRenderPipelineState:"), id, st->pipe_opaque);
        MSG1(void, enc, SEL_("setDepthStencilState:"), id, st->depth_opaque);
        MSG5(void, enc, SEL_("drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:"),
             uint64_t, (uint64_t)PRIMITIVE_TRIANGLE_STRIP, uint64_t, 0ull, uint64_t, 4ull, uint64_t, count, uint64_t, base);

        size_t bytes = bufs->has_frames ? sizeof(*g) : offsetof(Globals, reverse_base);
        MSG3(void, enc, SEL_("setFragmentBytes:length:atIndex:"), const void *, g, size_t, bytes, uint64_t, 0ull);
        if (bufs->has_frames) {
            MSG3(void, enc, SEL_("setFragmentBytes:length:atIndex:"), const void *, bufs->frames.posters,
                 size_t, sizeof(bufs->frames.posters), uint64_t, 8ull);
            MSG2(void, enc, SEL_("setFragmentSamplerState:atIndex:"), id, st->frame_sampler, uint64_t, 8ull);
            NSRange planes = {9, FRAME_SLOTS * 2};
            MSG2(void, enc, SEL_("setFragmentTextures:withRange:"), const id *, bufs->frames.textures, NSRange, planes);
        }
        MSG1(void, enc, SEL_("setRenderPipelineState:"), id, bufs->has_frames ? st->pipe_frames : st->pipe_alpha);
        MSG1(void, enc, SEL_("setDepthStencilState:"), id, st->depth_alpha);
        MSG5(void, enc, SEL_("drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:"),
             uint64_t, (uint64_t)PRIMITIVE_TRIANGLE_STRIP, uint64_t, 0ull, uint64_t, 4ull, uint64_t, count, uint64_t, base);
    }
    MSG0(void, enc, SEL_("endEncoding"));
}

static void encode_post(DarwinGpuState *st, id cmd, id target, id src, Scissor sc, PostParams *pp) {
    BOOL blend = pp->mode != 0;
    id pass = MSG0(id, (id)objc_getClass("MTLRenderPassDescriptor"), SEL_("renderPassDescriptor"));
    id color = MSG1(id, MSG0(id, pass, SEL_("colorAttachments")), SEL_("objectAtIndexedSubscript:"), uint64_t, 0ull);
    MTLClearColor none = { 0.0, 0.0, 0.0, 0.0 };
    MSG1(void, color, SEL_("setTexture:"), id, target);
    MSG1(void, color, SEL_("setLoadAction:"), uint64_t, (uint64_t)(blend ? LOAD_LOAD : LOAD_CLEAR));
    MSG1(void, color, SEL_("setStoreAction:"), uint64_t, (uint64_t)STORE_STORE);
    MSG1(void, color, SEL_("setClearColor:"), MTLClearColor, none);
    id enc = MSG1(id, cmd, SEL_("renderCommandEncoderWithDescriptor:"), id, pass);
    if (!enc) return;
    if (sc.w) MSG1(void, enc, SEL_("setScissorRect:"), Scissor, sc);
    MSG1(void, enc, SEL_("setRenderPipelineState:"), id, blend ? st->pipe_post_blend : st->pipe_post_copy);
    pp->src_w = MSG0(uint64_t, src, SEL_("width"));
    pp->src_h = MSG0(uint64_t, src, SEL_("height"));
    MSG3(void, enc, SEL_("setFragmentBytes:length:atIndex:"), const void *, pp, size_t, sizeof(*pp), uint64_t, 0ull);
    MSG2(void, enc, SEL_("setFragmentTexture:atIndex:"), id, src, uint64_t, 0ull);
    MSG2(void, enc, SEL_("setFragmentSamplerState:atIndex:"), id, st->post_sampler, uint64_t, 1ull);
    MSG3(void, enc, SEL_("drawPrimitives:vertexStart:vertexCount:"),
         uint64_t, 3ull /* MTLPrimitiveTypeTriangle */, uint64_t, 0ull, uint64_t, 3ull);
    MSG0(void, enc, SEL_("endEncoding"));
}

// Once vertical blending finishes the horizontal texture is dead. Keep
// the exact composited RGBA in its top rows until a contributor changes.
static void copy_panel(id cmd, id target, id crop, BlurBox b, BOOL restore) {
    typedef struct { uint64_t x, y, z; } Triple;
    typedef void (*Copy)(id, SEL, id, uint64_t, uint64_t, Triple, Triple, id, uint64_t, uint64_t, Triple);
    Triple at = {b.x, b.y, 0}, zero = {0}, size = {b.w, b.h, 1};
    id blit = MSG0(id, cmd, SEL_("blitCommandEncoder"));
    ((Copy)(void *)objc_msgSend)(blit,
        SEL_("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
        restore ? crop : target, 0, 0, restore ? zero : at, size,
        restore ? target : crop, 0, 0, restore ? at : zero);
    MSG0(void, blit, SEL_("endEncoding"));
}

static float word_f32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

// The depth buffer always matches the drawable it is paired with.
static id depth_texture_for(DarwinGpuState *st, id color_tex) {
    uint64_t w = MSG0(uint64_t, color_tex, SEL_("width"));
    uint64_t h = MSG0(uint64_t, color_tex, SEL_("height"));
    if (st->depth_tex && st->depth_w == w && st->depth_h == h) return st->depth_tex;
    release(&st->depth_tex);
    id desc = MSG4(id, (id)objc_getClass("MTLTextureDescriptor"),
                   SEL_("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"),
                   uint64_t, (uint64_t)PIXEL_DEPTH32_FLOAT, uint64_t, w, uint64_t, h, BOOL, 0);
    MSG1(void, desc, SEL_("setUsage:"), uint64_t, (uint64_t)TEXTURE_USAGE_RENDER_TARGET);
    // Every batch clears depth and discards it at the end of the pass.
    // On Apple GPUs the attachment can live entirely in tile memory.
    if (MSG1(BOOL, st->device, SEL_("supportsFamily:"), uint64_t, (uint64_t)GPU_FAMILY_APPLE2)) {
        MSG1(void, desc, SEL_("setStorageMode:"), uint64_t, (uint64_t)STORAGE_MEMORYLESS);
        st->depth_tex = MSG1(id, st->device, SEL_("newTextureWithDescriptor:"), id, desc);
    }
    if (!st->depth_tex) {
        MSG1(void, desc, SEL_("setStorageMode:"), uint64_t, (uint64_t)STORAGE_PRIVATE);
        st->depth_tex = MSG1(id, st->device, SEL_("newTextureWithDescriptor:"), id, desc);
    }
    st->depth_w = w;
    st->depth_h = h;
    return st->depth_tex;
}

static id new_words(id device, uint64_t count) {
    if (count > MSG0(uint64_t, device, SEL_("maxBufferLength")) / sizeof(uint32_t)) return NULL;
    // MTLResourceStorageModeShared = 0. The contents start as zeros.
    return MSG2(id, device, SEL_("newBufferWithLength:options:"),
                size_t, (size_t)(count * sizeof(uint32_t)), uint64_t, 0ull);
}

static uint64_t grown(uint64_t capacity, uint64_t count) {
    uint64_t twice = capacity * 2u;
    return count > twice ? count : twice;
}

// An empty store still has a buffer, because fs_scene always binds both.
static BOOL set_words(DarwinGpuState *st, WordStore *store, const uint32_t *words, uint64_t count, BOOL replaced) {
    if (!words && count) return 0;
    uint64_t from = replaced || count < store->held ? 0u : store->held;
    // Independent roots can have equal lengths and edit versions but different atlases.
    if (!st->layer && from && count <= store->capacity &&
        memcmp(MSG0(const void *, store->buf, SEL_("contents")), words, from * sizeof(*words))) {
        from = 0;
    }
    if (!store->buf || count > store->capacity || (from == 0u && store->held)) {
        uint64_t capacity = !store->buf ? (count > 4096u ? count : 4096u)
            : count > store->capacity ? grown(store->capacity, count) : store->capacity;
        id next = new_words(st->device, capacity);
        if (!next && capacity > count && count) next = new_words(st->device, capacity = count);
        if (!next) return 0;
        // A frame in flight keeps its own reference to the buffer it reads.
        release(&store->buf);
        store->buf = next;
        store->capacity = capacity;
        from = 0u;
    }
    if (count > from) {
        size_t run = (size_t)(count - from) * sizeof(uint32_t);
        memcpy(MSG0(uint32_t *, store->buf, SEL_("contents")) + from, words + from, run);
        st->uploaded_bytes += run;
    }
    store->held = count;
    return 1;
}

static void release_copies(FrameCopies *all) {
    if (!all || atomic_fetch_sub(&all->refs, 1) != 1) return;
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) release(&all->copies[i].buf);
    if (all->idle) dispatch_release(all->idle);
    free(all);
}

static FrameCopies *make_copies(void) {
    FrameCopies *all = calloc(1, sizeof(FrameCopies));
    if (!all) return NULL;
    atomic_init(&all->refs, 1);
    all->idle = dispatch_semaphore_create(FRAMES_IN_FLIGHT);
    if (!all->idle) {
        free(all);
        return NULL;
    }
    return all;
}

static void put_back(FrameCopies *all, FrameCopy *copy) {
    atomic_store(&copy->busy, 0);
    dispatch_semaphore_signal(all->idle);
}

// A copy of the stream no other frame is reading, with only the instances that changed since it
// was last used written to it. Waits for the GPU while all of them are in use.
static FrameCopy *take_copy(DarwinGpuState *st, const uint32_t *words, uint64_t count) {
    FrameCopies *all = st->frames_out;
    dispatch_semaphore_wait(all->idle, ~0ull);
    uint32_t i = 0;
    while (atomic_exchange(&all->copies[i].busy, 1)) i = (i + 1u) % FRAMES_IN_FLIGHT;
    FrameCopy *copy = &all->copies[i];
    if (!copy->buf || count > copy->capacity) {
        uint64_t capacity = grown(copy->capacity, count > 256u * INSTANCE_WORDS ? count : 256u * INSTANCE_WORDS);
        id next = new_words(st->device, capacity);
        if (!next) {
            put_back(all, copy);
            return NULL;
        }
        release(&copy->buf);
        copy->buf = next;
        copy->words = MSG0(uint32_t *, next, SEL_("contents"));
        copy->capacity = capacity;
        copy->held = 0;
    }
    st->uploaded_bytes += write_changed_instances(copy->words, copy->words, copy->held, words, count);
    if (count > copy->held) copy->held = count;
    return copy;
}

// Gives the copy back once the GPU is done with it. A frame the GPU gave up on wakes the pump,
// so the host asks hdarg_take_lost and draws it again.
static void return_copy_when_done(FrameCopies *all, FrameCopy *copy, id cmd, BOOL presenting) {
    atomic_fetch_add(&all->refs, 1);
    void (^completed)(id) = ^(id buffer) {
        // MTLCommandBufferStatusError = 5
        if (MSG0(uint64_t, buffer, SEL_("status")) == 5ull) {
            atomic_fetch_add(&all->failed, 1);
            atomic_store(&all->lost, 1);
            if (presenting)
                hdarg_wake_pump((uint64_t)(uintptr_t)MSG0(id, (id)objc_getClass("NSApplication"), SEL_("sharedApplication")));
        } else {
            atomic_store(&all->failed, 0);
        }
        put_back(all, copy);
        release_copies(all);
    };
    MSG1(void, cmd, SEL_("addCompletedHandler:"), id, (id)completed);
}

static void destroy_state(DarwinGpuState *st) {
    trace_release(st->trace);
    for (uint32_t i = 0; i < FRAME_SLOTS; ++i) release_frame(st->frames[i]);
    if (st->frame_cache) CFRelease(st->frame_cache);
    release(&st->pipe_frames);
    release(&st->frame_sampler);
    release_copies(st->frames_out);
    release(&st->images.buf);
    release(&st->outlines.buf);
    release(&st->depth_tex);
    release_post_targets(st);
    release(&st->post_sampler);
    release(&st->pipe_post_blend);
    release(&st->pipe_post_copy);
    release(&st->depth_alpha);
    release(&st->depth_opaque);
    release(&st->pipe_alpha);
    release(&st->pipe_opaque);
    release(&st->library);
    release(&st->offscreen_cmd);
    release(&st->offscreen_tex);
    release(&st->queue);
    release(&st->device);
    free(st);
}

void *hdarg_create(
    uint64_t metal_layer_ptr,
    uint32_t width,
    uint32_t height,
    const uint8_t *metallib_ptr, uint64_t metallib_len)
{
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)calloc(1, sizeof(DarwinGpuState));
    if (!st) {
        objc_autoreleasePoolPop(pool);
        return NULL;
    }
    atomic_init(&st->refs, 1);
    atomic_init(&st->uses_frames, 0);
    st->device = MTLCreateSystemDefaultDevice();
    if (!st->device) {
        free(st);
        objc_autoreleasePoolPop(pool);
        return NULL;
    }
    st->queue = MSG0(id, st->device, SEL_("newCommandQueue"));
    st->layer = (id)(uintptr_t)metal_layer_ptr;
    st->width = width ? width : 800u;
    st->height = height ? height : 600u;
    st->scale = 2.0f;

    if (st->layer) {
        MSG1(void, st->layer, SEL_("setDevice:"), id, st->device);
        MSG1(void, st->layer, SEL_("setPixelFormat:"), uint64_t, (uint64_t)PIXEL_BGRA8_UNORM);
        // The horizontal blur samples the drawable directly.
        MSG1(void, st->layer, SEL_("setFramebufferOnly:"), BOOL, 0);
        set_drawable_size(st);
    }
    build_pipelines(st, metallib_ptr, metallib_len);
    st->frames_out = make_copies();
    if (!st->queue || !st->pipe_opaque || !st->frames_out || !set_words(st, &st->outlines, NULL, 0, 0) ||
        !set_words(st, &st->images, NULL, 0, 0)) {
        // The reason is already on stderr; the host reports GpuInitFailed.
        destroy_state(st);
        st = NULL;
    }

    if (st && st->layer) {
        lock_layers();
        st->next = layers;
        layers = st;
        unlock_layers();
    }
    objc_autoreleasePoolPop(pool);
    return st;
}

// Only the traced pump enables this.
void hdarg_trace_begin(void *gpu, const uint32_t *events, uint64_t words, uint64_t count, uint64_t refresh) {
    DarwinGpuState *st = gpu;
    if (!st || count > words / 8) return;
    if (!st->trace) {
        st->trace = trace_new(st->uploaded_bytes, 0);
        if (!st->trace) return;
    }
    trace_begin(st->trace);
    st->trace->pending[REFRESH_US] = (uint32_t)refresh;
    st->trace->pending[NOMINAL_US] = refresh >> 32;
    for (uint64_t i = 0; i < count; ++i) {
        const uint32_t *ev = events + 8 * i;
        trace_input(st->trace, ev[0], ((uint64_t)ev[7] << 32) | ev[6]);
    }
}

void hdarg_trace_mark(void *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    DarwinGpuState *st = gpu;
    if (st && st->trace) trace_mark(st->trace, phase, layout, paint, reuse);
}

void hdarg_trace_work(void *gpu, uint64_t views, uint64_t glyphs) {
    DarwinGpuState *st = gpu;
    if (!st || !st->trace) return;
    st->trace->pending[VIEW_CALLS] = views;
    st->trace->pending[SHAPED_GLYPHS] = glyphs;
}

uint32_t hdarg_input_pending(void *gpu, uint32_t limit_us) {
    DarwinGpuState *st = gpu;
    return st && trace_input_pending(st->trace, trace_us(), limit_us);
}

void hdarg_trace_detail(void *gpu, uint32_t kind) {
    DarwinGpuState *st = gpu;
    if (st && st->trace) trace_detail(st->trace, kind, trace_us());
}

uint32_t hdarg_trace_read(void *gpu, uint8_t *out, uint64_t cap, uint32_t frozen) {
    DarwinGpuState *st = gpu;
    return trace_dump(st ? st->trace : NULL, out, cap, frozen);
}

void hdarg_destroy(void *gpu) {
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    if (st && st->layer) {
        lock_layers();
        DarwinGpuState **link = &layers;
        while (*link && *link != st) link = &(*link)->next;
        if (*link) *link = st->next;
        unlock_layers();
        id pending = atomic_exchange(&st->pending, NULL);
        release(&pending);
    }
    release_gpu(st);
    objc_autoreleasePoolPop(pool);
}

int32_t hdarg_resize(void *gpu, uint32_t width, uint32_t height, float scale_factor) {
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    if (!st) {
        objc_autoreleasePoolPop(pool);
        return -1;
    }
    BOOL tracking = st->layer && MSG0(BOOL, st->layer, SEL_("presentsWithTransaction"));
    fit_drawable(st, width ? width : 1u, height ? height : 1u,
                 scale_factor > 0.0f ? scale_factor : 1.0f, tracking);
    objc_autoreleasePoolPop(pool);
    return 0;
}

int32_t hdarg_upload_outlines(void *gpu, const uint32_t *texels, uint64_t count) {
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    BOOL sent = st && set_words(st, &st->outlines, texels, count, 0);
    objc_autoreleasePoolPop(pool);
    return sent ? 0 : FAILED;
}

// Packed premultiplied RGBA8 words of ui_core.image.ImageStore, sampled by KIND_IMAGE instances.
int32_t hdarg_upload_images(void *gpu, const uint32_t *pixels, uint64_t count, uint32_t replaced) {
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    BOOL sent = st && set_words(st, &st->images, pixels, count, replaced != 0u);
    objc_autoreleasePoolPop(pool);
    return sent ? 0 : FAILED;
}

uint64_t hdarg_uploaded_bytes(void *gpu) {
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    return st ? st->uploaded_bytes : 0u;
}

uint32_t hdarg_take_lost(void *gpu) {
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    return st ? atomic_exchange(&st->frames_out->lost, 0) : 0u;
}

// Encodes one whole frame of the instance stream into `color_tex`.
static void encode_frame(
    DarwinGpuState *st, id cmd, id color_tex, id depth_tex, id instances,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    MTLClearColor clear = {
        (double)((bg_rgba >> 24) & 0xffu) / 255.0,
        (double)((bg_rgba >> 16) & 0xffu) / 255.0,
        (double)((bg_rgba >> 8) & 0xffu) / 255.0,
        (double)(bg_rgba & 0xffu) / 255.0,
    };
    uint64_t inst_count = instances_len / INSTANCE_WORDS;

    FrameBuffers bufs = {.outlines = st->outlines.buf, .images = st->images.buf, .instances = instances};
    if (inst_count > 0u) {
        bufs.has_frames = capture_frames(st, cmd, &bufs.frames);
    }
    Globals g = { .viewport_w = viewport_w, .viewport_h = viewport_h, .scale_factor = scale_factor };

    // Blur and layer markers cut the stream into batches. Without the post pipelines or their
    // targets the markers are skipped and everything draws straight into the drawable.
    BOOL post_ok = st->pipe_post_copy && st->pipe_post_blend && st->post_sampler;
    if (post_ok) post_ok = ensure_post_targets(st, color_tex, instances_ptr, inst_count, scale_factor);

    // The render-target stack: the drawable, then one offscreen target per open layer.
    id stack_tex[MAX_LAYER_DEPTH + 1u];
    float stack_opacity[MAX_LAYER_DEPTH + 1u];
    BOOL stack_fresh[MAX_LAYER_DEPTH + 1u]; // not drawn into yet: its first pass clears it
    uint32_t top = 0u;
    stack_tex[0] = color_tex;
    stack_opacity[0] = 1.0f;
    stack_fresh[0] = 1;
    MTLClearColor transparent = { 0.0, 0.0, 0.0, 0.0 };

    uint64_t starts[MAX_LAYER_DEPTH + 1u] = {0};
    uint64_t panel_index = 0;
    BlurResources resources = {0};
    if (post_ok && st->panel_count) {
        resources = (BlurResources){ MSG0(const uint32_t *, bufs.outlines, SEL_("contents")),
            MSG0(const uint32_t *, bufs.images, SEL_("contents")), st->outlines.held, st->images.held,
            bufs.has_frames };
    }
    uint64_t batch_start = 0u;
    for (uint64_t i = 0; i <= inst_count; i++) {
        uint32_t kind = 0u;
        const uint32_t *w = NULL;
        if (i < inst_count) {
            w = instances_ptr + i * 32u;
            kind = w[17];
            BOOL marker = post_ok
                && (kind == KIND_BACKDROP_BLUR || kind == KIND_LAYER || kind == KIND_LAYER_END);
            if (!marker) continue;
        }
        // Flush what came before this marker (or the tail of the stream). A target that has not
        // been drawn into yet gets its clear even when the batch is empty.
        if (i > batch_start || stack_fresh[top]) {
            encode_batch(st, cmd, stack_tex[top], depth_tex, stack_fresh[top],
                         top == 0u ? clear : transparent, &g, &bufs, batch_start, i - batch_start);
            stack_fresh[top] = 0;
        }
        batch_start = i + 1u;
        if (i == inst_count) break;

        if (kind == KIND_BACKDROP_BLUR) {
            uint64_t index = panel_index++;
            Backdrop *panel = &st->panels[index];
            BlurBox box = panel->box;
            if (!box.w) continue;
            if (atomic_load(&st->frames_out->failed)) panel->valid = 0;
            backdrop_update(st->panels, index, instances_ptr, starts[top], i, st->post_w, st->post_h,
                            scale_factor, viewport_w, viewport_h, bg_rgba, resources);
            id texture = st->crops[index];
            if (!panel->hit) {
                PostParams pp = {.origin_x = box.x, .origin_y = box.sy, .scale = scale_factor,
                                 .radius = box.radius, .clip_flags = w[30] & ~15u};
                memcpy(pp.rect, w, 16);
                memcpy(pp.radii, w + 4, 16);
                memcpy(pp.clip, w + 24, 16);
                encode_post(st, cmd, texture, stack_tex[top], (Scissor){0, 0, box.w, box.sh}, &pp);
                pp.mode = 1;
                encode_post(st, cmd, stack_tex[top], texture, (Scissor){box.x, box.y, box.w, box.h}, &pp);
            }
            copy_panel(cmd, stack_tex[top], texture, box, panel->hit);
        } else if (kind == KIND_LAYER) {
            if (top < MAX_LAYER_DEPTH) {
                stack_tex[top + 1u] = st->post_tex[top];
                stack_opacity[top + 1u] = word_f32(w[18]);
                stack_fresh[top + 1u] = 1;
                top += 1u;
                starts[top] = i + 1;
            }
        } else if (top > 0u) { // KIND_LAYER_END
            if (stack_fresh[top]) {
                // An empty layer still has to be cleared before it is composited.
                encode_batch(st, cmd, stack_tex[top], depth_tex, 1, transparent, &g, &bufs, 0u, 0u);
            }
            PostParams pp = {.opacity = stack_opacity[top], .mode = 2u};
            id layer = stack_tex[top];
            top -= 1u;
            encode_post(st, cmd, stack_tex[top], layer, (Scissor){0}, &pp);
        }
    }
    // Composite any layers left open at the end of the stream.
    while (top > 0u) {
        PostParams pp = {.opacity = stack_opacity[top], .mode = 2u};
        id layer = stack_tex[top];
        top -= 1u;
        if (!stack_fresh[top + 1u]) encode_post(st, cmd, stack_tex[top], layer, (Scissor){0}, &pp);
    }
}

int32_t hdarg_submit_frame(
    void *gpu,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    void *pool = objc_autoreleasePoolPush();
    DarwinGpuState *st = (DarwinGpuState *)gpu;
    if (!st || !st->layer || atomic_load(&st->frames_out->failed) >= MAX_FAILED_FRAMES) {
        objc_autoreleasePoolPop(pool);
        return FAILED;
    }

    // The window opens before its backing scale is known here, so follow what the frame says.
    uint32_t vw = viewport_w >= 1.0f ? (uint32_t)viewport_w : 1u;
    uint32_t vh = viewport_h >= 1.0f ? (uint32_t)viewport_h : 1u;
    BOOL transaction = MSG0(BOOL, st->layer, SEL_("presentsWithTransaction"));
    if (scale_factor > 0.0f) fit_drawable(st, vw, vh, scale_factor, transaction);

    // Written before the drawable is taken, which is then held for as short as possible.
    FrameCopy *copy = take_copy(st, instances_ptr, instances_len / INSTANCE_WORDS * INSTANCE_WORDS);
    if (!copy) {
        objc_autoreleasePoolPop(pool);
        return FAILED;
    }
    FrameTrace *history = st->trace;
    TimingSlot *slot = trace_frame(history, st->uploaded_bytes);
    if (slot) slot->row[ACQUIRE_START_US] = trace_us();
    id drawable = MSG0(id, st->layer, SEL_("nextDrawable"));
    // A timeout still has a measured acquisition duration. COMMIT_US remains
    // zero unless a command buffer is actually submitted.
    if (slot) slot->row[DRAWABLE_US] = trace_us();
    id cmd = drawable ? MSG0(id, st->queue, SEL_("commandBuffer")) : NULL;
    if (!cmd) {
        put_back(st->frames_out, copy);
        // Preserve a slow acquisition, without manufacturing a submit.
        if (slot) trace_detect(history, slot->row[SEQ], slot->start, trace_us());
        objc_autoreleasePoolPop(pool);
        return NOT_SHOWN;
    }
    if (slot) {
        // A callback can outlive the window. It holds the trace, never the
        // DarwinGpuState or drawable. No waiting on the UI or GPU queue.
        uint64_t seq = slot->row[SEQ], start = slot->start;
        atomic_fetch_add_explicit(&history->refs, 3, memory_order_relaxed);
        void (^scheduled)(id) = ^(id buffer) {
            (void)buffer;
            // Callback arrival can lag the actual start of GPU work.
            trace_publish(&slot->command[0], seq, trace_us());
            trace_release(history);
        };
        void (^completed)(id) = ^(id buffer) {
            atomic_fetch_sub(&history->in_flight, 1);
            double times[] = {
                MSG0(double, buffer, SEL_("GPUStartTime")),
                MSG0(double, buffer, SEL_("GPUEndTime")),
                MSG0(double, buffer, SEL_("kernelStartTime")),
                MSG0(double, buffer, SEL_("kernelEndTime"))
            };
            for (unsigned i = 0; i < 4; ++i)
                trace_publish(&slot->command[i+1], seq, times[i] > 0 ? (uint64_t)(times[i]*1e6) : 0);
            trace_release(history);
        };
        void (^presented)(id) = ^(id shown) {
            double seconds = MSG0(double, shown, SEL_("presentedTime"));
            uint64_t display = seconds > 0 ? (uint64_t)(seconds * 1e6) : 0;
            // Publish the callback time before the display result. The
            // sequence guard rejects both writes if the slot has wrapped.
            trace_publish(&slot->callback, seq, trace_us());
            if (trace_publish(&slot->display, seq, display))
                trace_detect(history, seq, start, display);
            trace_release(history);
        };
        MSG1(void, cmd, SEL_("addScheduledHandler:"), id, (id)scheduled);
        MSG1(void, cmd, SEL_("addCompletedHandler:"), id, (id)completed);
        MSG1(void, drawable, SEL_("addPresentedHandler:"), id, (id)presented);
    }
    return_copy_when_done(st->frames_out, copy, cmd, 1);
    id color_tex = MSG0(id, drawable, SEL_("texture"));
    id depth_tex = depth_texture_for(st, color_tex);

    // The full drawable is the Metal viewport, including for layer and blur
    // passes. Mapping using the smaller window size would stretch the UI.
    if (transaction) {
        viewport_w = (float)st->width;
        viewport_h = (float)st->height;
    }
    encode_frame(st, cmd, color_tex, depth_tex, copy->buf, instances_ptr, instances_len,
                 viewport_w, viewport_h, scale_factor, bg_rgba);

    if (slot) {
        BOOL sync = MSG0(BOOL, st->layer, SEL_("displaySyncEnabled"));
        slot->row[PRESENTATION_MODE] = !sync ? 2 : transaction ? 3 : 1;
    }
    if (transaction) {
        // Live resize: the window pump is suspended inside AppKit's resize step, waiting for this
        // frame. Render it now and leave the present to the pump (see hdarg_take_pending_drawable).
        trace_commit(history, slot);
        MSG0(void, cmd, SEL_("commit"));
        MSG0(void, cmd, SEL_("waitUntilScheduled"));
        if (slot) slot->row[TRANSACTION_READY_US] = trace_us();
        MSG0(id, drawable, SEL_("retain"));
        void *stale = atomic_exchange(&st->pending, (void *)drawable);
        if (stale) MSG0(void, (id)stale, SEL_("release"));
    } else {
        MSG1(void, cmd, SEL_("presentDrawable:"), id, drawable);
        trace_commit(history, slot);
        MSG0(void, cmd, SEL_("commit"));
    }

    objc_autoreleasePoolPop(pool);
    return 0;
}

static id offscreen_target(DarwinGpuState *st, uint64_t width, uint64_t height) {
    id tex = st->offscreen_tex;
    if (tex && MSG0(uint64_t, tex, SEL_("width")) == width &&
        MSG0(uint64_t, tex, SEL_("height")) == height) return tex;
    id desc = MSG4(id, (id)objc_getClass("MTLTextureDescriptor"),
                   SEL_("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"),
                   uint64_t, (uint64_t)PIXEL_BGRA8_UNORM, uint64_t, width, uint64_t, height, BOOL, 0);
    MSG1(void, desc, SEL_("setUsage:"), uint64_t, (uint64_t)(TEXTURE_USAGE_SHADER_READ | TEXTURE_USAGE_RENDER_TARGET));
    MSG1(void, desc, SEL_("setStorageMode:"), uint64_t, 0ull); // Shared for getBytes.
    return MSG1(id, st->device, SEL_("newTextureWithDescriptor:"), id, desc);
}

int32_t hdarg_submit_offscreen(
    void *gpu,
    const uint32_t *instances_ptr, uint64_t instances_len,
    uint32_t width, uint32_t height, float scale_factor, uint32_t bg_rgba)
{
    DarwinGpuState *st = gpu;
    if (!st || !width || !height || width > 16384 || height > 16384 ||
        (!instances_ptr && instances_len) || instances_len % INSTANCE_WORDS) return FAILED;

    void *pool = objc_autoreleasePoolPush();
    id target = offscreen_target(st, width, height);
    id depth = target ? depth_texture_for(st, target) : NULL;
    id cmd = depth ? MSG0(id, st->queue, SEL_("commandBuffer")) : NULL;
    FrameCopy *copy = cmd ? take_copy(st, instances_ptr, instances_len) : NULL;
    if (!copy) {
        if (target != st->offscreen_tex) release(&target);
        objc_autoreleasePoolPop(pool);
        return FAILED;
    }
    return_copy_when_done(st->frames_out, copy, cmd, 0);
    float scale = scale_factor > 0.0f ? scale_factor : 1.0f;
    encode_frame(st, cmd, target, depth, copy->buf, instances_ptr, instances_len,
                 (float)width / scale, (float)height / scale, scale, bg_rgba);
    MSG0(void, cmd, SEL_("commit"));

    // One queue orders writes. Each command buffer retains the textures it uses
    // across resize or close. Only the latest command is needed for readback.
    if (target != st->offscreen_tex) {
        release(&st->offscreen_tex);
        st->offscreen_tex = target;
    }
    release(&st->offscreen_cmd);
    st->offscreen_cmd = MSG0(id, cmd, SEL_("retain"));
    objc_autoreleasePoolPop(pool);
    return 0;
}

int32_t hdarg_read_back(void *gpu, uint8_t *rgba, uint64_t len) {
    DarwinGpuState *st = gpu;
    if (!st || !st->offscreen_cmd || !rgba) return FAILED;
    void *pool = objc_autoreleasePoolPush();
    uint64_t width = MSG0(uint64_t, st->offscreen_tex, SEL_("width"));
    uint64_t height = MSG0(uint64_t, st->offscreen_tex, SEL_("height"));
    uint64_t need = width * height * 4u;
    if (len < need) {
        objc_autoreleasePoolPop(pool);
        return FAILED;
    }
    MSG0(void, st->offscreen_cmd, SEL_("waitUntilCompleted"));
    if (MSG0(uint64_t, st->offscreen_cmd, SEL_("status")) != 4ull) {
        objc_autoreleasePoolPop(pool);
        return FAILED;
    }
    MTLRegion region = { { 0u, 0u, 0u }, { width, height, 1u } };
    MSG4(void, st->offscreen_tex, SEL_("getBytes:bytesPerRow:fromRegion:mipmapLevel:"),
         void *, rgba, uint64_t, width * 4u, MTLRegion, region, uint64_t, 0ull);
    for (uint64_t i = 0; i < need; i += 4u) {
        uint8_t b = rgba[i];
        rgba[i] = rgba[i + 2u];
        rgba[i + 2u] = b;
    }
    objc_autoreleasePoolPop(pool);
    return 0;
}

// `runloop_ptr` is the wake token hdarw_open reports: the NSApplication. Posting an
// application-defined event is thread-safe and makes the Initial pump's
// nextEventMatchingMask: return at once.
int32_t hdarg_wake_pump(uint64_t runloop_ptr) {
    id app = (id)(uintptr_t)runloop_ptr;
    if (!app) return -1;
    void *pool = objc_autoreleasePoolPush();
    CGPoint origin = { 0.0, 0.0 };
    id ev = ((id (*)(id, SEL, uint64_t, CGPoint, uint64_t, double, int64_t, id, int16_t, int64_t, int64_t))(void *)objc_msgSend)(
        (id)objc_getClass("NSEvent"),
        sel_registerName("otherEventWithType:location:modifierFlags:timestamp:windowNumber:context:subtype:data1:data2:"),
        15ull /* NSEventTypeApplicationDefined */, origin, 0ull, 0.0, 0, NULL, 0, 0, 0);
    if (ev) MSG2(void, app, sel_registerName("postEvent:atStart:"), id, ev, BOOL, 0);
    objc_autoreleasePoolPop(pool);
    return ev ? 0 : -1;
}
