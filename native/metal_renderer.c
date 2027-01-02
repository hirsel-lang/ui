// Shared Metal renderer for Apple arm64. No SDK headers are required for
// the foreign archive. The renderer owns each retained layer and the command queue.
#include "metal_renderer.h"
#include "apple_objc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "instance_runs.h"
#include "../hosts/frame_trace.h"
#include "uber_metal_src.h"

typedef struct { uint64_t location, length; } NSRange;
typedef struct { double red; double green; double blue; double alpha; } MTLClearColor;
typedef struct { struct { uint64_t x, y, z; } origin; struct { uint64_t width, height, depth; } size; } MTLRegion;

extern id const MTLCommandBufferErrorDomain;
extern id MTLCreateSystemDefaultDevice(void);
extern void *dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);
extern void dispatch_release(void *object);
extern void *dispatch_semaphore_create(intptr_t value);
extern intptr_t dispatch_semaphore_wait(void *semaphore, uint64_t timeout);
extern intptr_t dispatch_semaphore_signal(void *semaphore);

#define SEL_(name) sel_registerName(name)
// ui_core.scene kinds that are not drawn as uber quads.
#define KIND_LAYER 8u
#define KIND_LAYER_END 9u
#define KIND_BACKDROP_BLUR 11u
#define MAX_LAYER_DEPTH 4u
#include "backdrop.h"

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

#define FRAMES_IN_FLIGHT 3u
#define MAX_FAILED_FRAMES 8u

// One copy of the instance stream per frame the GPU may still be reading. A command buffer's
// completion handler can outlive the window, so it holds this and never the HuiMetal.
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
    atomic_uint invalidate;
    void *reports;      // guards loss callbacks across detach
    uint64_t generation;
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

typedef struct {
    id drawable;
    FrameTrace *history;
    TimingSlot *slot;
    uint64_t seq, start;
} Presentation;

struct HuiMetal {
    HuiMetalSurface surface;
    bool detached;
    id last_cmd;
    Presentation pending;
    atomic_flag bindings_lock;
    atomic_uint uses_frames;
    DirectFrame *frames[FRAME_SLOTS];
    id pipe_frames;
    id frame_sampler;
    void *frame_cache;
    id device;
    id queue;
    id offscreen_tex;
    id offscreen_cmd;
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
    FrameTrace *trace;
};

static void lock_bindings(HuiMetal *st) {
    while (atomic_flag_test_and_set_explicit(&st->bindings_lock, memory_order_acquire)) {}
}

static void unlock_bindings(HuiMetal *st) {
    atomic_flag_clear_explicit(&st->bindings_lock, memory_order_release);
}

static void report(const char *what, id err) {
    const char *why = "unknown error";
    if (err) {
        id desc = MSG0(id, err, SEL_("localizedDescription"));
        if (desc) why = MSG0(const char *, desc, SEL_("UTF8String"));
    }
    fprintf(stderr, "Metal: %s: %s\n", what, why);
}

static void release(id *obj) {
    if (*obj) MSG0(void, *obj, SEL_("release"));
    *obj = NULL;
}

static id make_pipeline(HuiMetal *st, const char *vs, const char *fs, BOOL blend, BOOL depth) {
    id vfn = MSG1(id, st->library, SEL_("newFunctionWithName:"), id, ns(vs));
    id ffn = MSG1(id, st->library, SEL_("newFunctionWithName:"), id, ns(fs));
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
        fprintf(stderr, "Metal: shader function %s or %s is missing\n", vs, fs);
    }
    if (vfn) MSG0(void, vfn, SEL_("release"));
    if (ffn) MSG0(void, ffn, SEL_("release"));
    return pipe;
}

static id make_depth_state(HuiMetal *st, uint64_t compare, BOOL write) {
    id desc = MSG0(id, MSG0(id, (id)objc_getClass("MTLDepthStencilDescriptor"), SEL_("alloc")), SEL_("init"));
    MSG1(void, desc, SEL_("setDepthCompareFunction:"), uint64_t, compare);
    MSG1(void, desc, SEL_("setDepthWriteEnabled:"), BOOL, write);
    id state = MSG1(id, st->device, SEL_("newDepthStencilStateWithDescriptor:"), id, desc);
    MSG0(void, desc, SEL_("release"));
    return state;
}

static id make_sampler(HuiMetal *st, uint64_t filter) {
    id desc = MSG0(id, MSG0(id, (id)objc_getClass("MTLSamplerDescriptor"), SEL_("alloc")), SEL_("init"));
    MSG1(void, desc, SEL_("setMinFilter:"), uint64_t, filter);
    MSG1(void, desc, SEL_("setMagFilter:"), uint64_t, filter);
    id sampler = MSG1(id, st->device, SEL_("newSamplerStateWithDescriptor:"), id, desc);
    MSG0(void, desc, SEL_("release"));
    return sampler;
}

static void build_pipelines(HuiMetal *st, const uint8_t *metallib_ptr, uint64_t metallib_len) {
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
                           id, ns((const char *)UBER_METAL_SRC), id, NULL, id *, &err);
        if (!st->library) report("embedded Metal shaders", err);
    }
    if (!st->library) return;
    st->pipe_opaque = make_pipeline(st, "vs_opaque", "fs_opaque", 0, 1);
    st->pipe_alpha = make_pipeline(st, "vs_scene", "fs_scene", 1, 1);
    // A frame with a mask or blur must acquire its post passes before drawing.
    st->pipe_post_copy = make_pipeline(st, "vs_main", "fs_main", 0, 0);
    st->pipe_post_blend = make_pipeline(st, "vs_main", "fs_main", 1, 0);
    st->post_sampler = make_sampler(st, SAMPLER_FILTER_NEAREST);
    st->depth_opaque = make_depth_state(st, COMPARE_LESS_EQUAL, 1);
    st->depth_alpha = make_depth_state(st, COMPARE_LESS_EQUAL, 0);
    if (!st->pipe_alpha || !st->depth_opaque || !st->depth_alpha) release(&st->pipe_opaque);
}

static id make_color_texture(HuiMetal *st, uint64_t w, uint64_t h) {
    id desc = MSG4(id, (id)objc_getClass("MTLTextureDescriptor"),
                   SEL_("texture2DDescriptorWithPixelFormat:width:height:mipmapped:"),
                   uint64_t, (uint64_t)PIXEL_BGRA8_UNORM, uint64_t, w, uint64_t, h, BOOL, 0);
    MSG1(void, desc, SEL_("setUsage:"), uint64_t, (uint64_t)(TEXTURE_USAGE_SHADER_READ | TEXTURE_USAGE_RENDER_TARGET));
    MSG1(void, desc, SEL_("setStorageMode:"), uint64_t, (uint64_t)STORAGE_PRIVATE);
    return MSG1(id, st->device, SEL_("newTextureWithDescriptor:"), id, desc);
}

static void release_post_targets(HuiMetal *st) {
    while (st->post_count) release(&st->post_tex[--st->post_count]);
    for (uint64_t i = 0; i < st->panel_count; ++i) release(&st->crops[i]);
    free_backdrops(st->panels, st->panel_count);
    free(st->crops);
    st->crops = NULL;
    st->panels = NULL;
    st->panel_count = 0;
}

// A command buffer retains the textures it uses, including across resize.
static BOOL ensure_post_targets(HuiMetal *st, id color_tex, const uint32_t *words,
                                uint64_t count, float scale) {
    uint64_t n;
    uint32_t needed = post_counts(words, count, &n);
    if (!needed && !n) {
        release_post_targets(st);
        return 1;
    }
    if (!st->pipe_post_blend || !st->post_sampler || (n && !st->pipe_post_copy)) return 0;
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

extern void CFRelease(const void *);
extern uint8_t CFEqual(const void *, const void *);
extern void *CVBufferRetain(void *);
extern void CVBufferRelease(void *);
extern void *CVBufferCopyAttachment(void *, id, uint32_t *);
extern id const kCVImageBufferYCbCrMatrixKey;
extern id const kCVImageBufferYCbCrMatrix_ITU_R_709_2;
extern id const kCVImageBufferYCbCrMatrix_ITU_R_601_4;
extern void *CVPixelBufferGetIOSurface(void *);
extern uint32_t CVPixelBufferGetPixelFormatType(void *);
extern size_t CVPixelBufferGetPlaneCount(void *);
extern size_t CVPixelBufferGetWidthOfPlane(void *, size_t);
extern size_t CVPixelBufferGetHeightOfPlane(void *, size_t);
extern int32_t CVMetalTextureCacheCreate(const void *, const void *, id, const void *, void **);
extern int32_t CVMetalTextureCacheCreateTextureFromImage(const void *, void *, void *, const void *,
                                                        uint64_t, size_t, size_t, size_t, void **);
extern id CVMetalTextureGetTexture(void *);

struct DirectFrame {
    atomic_uint refs;
    uint32_t channel, base, dims, range, bt709;
    void *pixels, *mapping[2];
    id texture[2]; // Borrowed from mappings until the command buffer finishes.
};

static void release_frame(DirectFrame *frame) {
    if (!frame || atomic_fetch_sub(&frame->refs, 1) != 1) return;
    for (int i = 0; i < 2; ++i) if (frame->mapping[i]) CFRelease(frame->mapping[i]);
    if (frame->pixels) CVBufferRelease(frame->pixels);
    free(frame);
}

static uint32_t frame_slot(HuiMetal *st, uint32_t channel, uint32_t base) {
    uint32_t slot = FRAME_SLOTS;
    for (uint32_t i = 0; i < FRAME_SLOTS; ++i) {
        DirectFrame *cur = st->frames[i];
        if (!cur) {
            if (slot == FRAME_SLOTS) slot = i;
        } else if (cur->channel == channel) slot = i;
        else if (cur->base == base) return FRAME_SLOTS; // Ambiguous poster.
    }
    return slot;
}

static BOOL map_plane(DirectFrame *f, void *cache, size_t index, uint64_t format, size_t w, size_t h) {
    if (!w || !h || CVMetalTextureCacheCreateTextureFromImage(NULL, cache, f->pixels, NULL,
            format, w, h, index, &f->mapping[index]) || !f->mapping[index]) return 0;
    f->texture[index] = CVMetalTextureGetTexture(f->mapping[index]);
    return f->texture[index] != NULL;
}

static BOOL map_planes(DirectFrame *f, void *cache, uint32_t w, uint32_t h) {
    enum { R8_UNORM = 10, RG8_UNORM = 30 };
    void *src = f->pixels;
    uint32_t format = CVPixelBufferGetPixelFormatType(src);
    if (format == 0x42475241) return map_plane(f, cache, 0, PIXEL_BGRA8_UNORM, w, h);
    if ((format != 0x34323066 && format != 0x34323076) || CVPixelBufferGetPlaneCount(src) != 2)
        return 0;
    f->range = format == 0x34323066 ? 1 : 2; // 420f full range or 420v video range
    // Unspecified NV12 uses BT.601, as in Flutter's macOS embedder.
    // For other matrices leave the frame for Core Image conversion.
    void *matrix = CVBufferCopyAttachment(src, kCVImageBufferYCbCrMatrixKey, NULL);
    if (matrix) {
        f->bt709 = CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);
        BOOL supported = f->bt709 || CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_601_4);
        CFRelease(matrix);
        if (!supported) return 0;
    }
    return map_plane(f, cache, 0, R8_UNORM, CVPixelBufferGetWidthOfPlane(src, 0), CVPixelBufferGetHeightOfPlane(src, 0)) &&
           map_plane(f, cache, 1, RG8_UNORM, CVPixelBufferGetWidthOfPlane(src, 1), CVPixelBufferGetHeightOfPlane(src, 1));
}

// Keep the previous binding if a buffer cannot be mapped, the app supplied
// an older metallib, or the requested poster belongs to another producer.
static BOOL map_frame(HuiMetal *st, uint32_t channel, uint32_t base, uint32_t dims,
                      void *pixels, uint32_t w, uint32_t h) {
    if (!st || st->detached || !pixels || !CVPixelBufferGetIOSurface(pixels)) return 0;
    uint32_t slot = frame_slot(st, channel, base);
    if (slot == FRAME_SLOTS) return 0;
    if (!st->pipe_frames) {
        st->pipe_frames = make_pipeline(st, "vs_scene", "fs_frames", 1, 1);
        if (!st->pipe_frames) return 0;
    }
    if (!st->frame_sampler) {
        st->frame_sampler = make_sampler(st, SAMPLER_FILTER_LINEAR);
        if (!st->frame_sampler) return 0;
    }
    if (!st->frame_cache && CVMetalTextureCacheCreate(NULL, NULL, st->device, NULL, &st->frame_cache))
        return 0;
    DirectFrame *fresh = calloc(1, sizeof(*fresh));
    if (!fresh) return 0;
    atomic_init(&fresh->refs, 1);
    fresh->channel = channel;
    fresh->base = base;
    fresh->dims = dims;
    fresh->pixels = CVBufferRetain(pixels);
    if (!map_planes(fresh, st->frame_cache, w, h)) {
        release_frame(fresh);
        return 0;
    }
    lock_bindings(st);
    DirectFrame *old = st->frames[slot];
    st->frames[slot] = fresh;
    atomic_store(&st->uses_frames, 1);
    unlock_bindings(st);
    release_frame(old);
    return 1;
}

HUI_METAL_API uint32_t hui_metal_map_frame(HuiMetal *st, uint32_t channel, uint32_t base, uint32_t dims,
                                           void *pixels, uint32_t w, uint32_t h) {
    void *pool = objc_autoreleasePoolPush();
    BOOL mapped = map_frame(st, channel, base, dims, pixels, w, h);
    objc_autoreleasePoolPop(pool);
    return mapped;
}

HUI_METAL_API uint32_t hui_metal_unmap_frame(HuiMetal *st, uint32_t channel) {
    if (!st) return 0;
    DirectFrame *old = NULL;
    BOOL any = 0;
    lock_bindings(st);
    for (uint32_t i = 0; i < FRAME_SLOTS; ++i) {
        if (!st->frames[i]) continue;
        if (st->frames[i]->channel == channel) {
            old = st->frames[i];
            st->frames[i] = NULL;
        } else any = 1;
    }
    atomic_store(&st->uses_frames, any);
    unlock_bindings(st);
    BOOL removed = old != NULL;
    release_frame(old);
    return removed;
}

typedef struct {
    uint32_t posters[FRAME_SLOTS][4];
    id textures[FRAME_SLOTS * 2];
} FrameBindings;

typedef struct {
    DirectFrame *frames[FRAME_SLOTS];
} RetainedFrames;

// Core Video requires the CVMetalTexture itself, in addition to its
// MTLTexture, to remain live through completion. A single immutable
// snapshot covers every batch, including layers and backdrop blurs.
static BOOL capture_frames(HuiMetal *st, FrameBindings *out, RetainedFrames *held) {
    if (!atomic_load(&st->uses_frames)) return 0;
    uint32_t n = 0;
    lock_bindings(st);
    for (uint32_t i = 0; i < FRAME_SLOTS; ++i) {
        DirectFrame *f = st->frames[i];
        if (!f) continue;
        atomic_fetch_add(&f->refs, 1);
        held->frames[n] = f;
        out->posters[n][0] = f->base;
        out->posters[n][1] = f->dims;
        out->posters[n][2] = f->range;
        out->posters[n][3] = f->bt709;
        out->textures[n] = f->texture[0];
        out->textures[FRAME_SLOTS + n] = f->range ? f->texture[1] : f->texture[0];
        ++n;
    }
    unlock_bindings(st);
    if (!n) return 0;
    // Valid resources in all shader slots, zero dimensions in unused keys.
    for (uint32_t i = n; i < FRAME_SLOTS; ++i)
        out->textures[i] = out->textures[FRAME_SLOTS + i] = out->textures[0];
    return 1;
}

static void release_retained_frames(const RetainedFrames *held) {
    for (uint32_t i = 0; i < FRAME_SLOTS && held->frames[i]; ++i) release_frame(held->frames[i]);
}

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
static BOOL encode_batch(
    HuiMetal *st, id cmd, id target, id depth_tex,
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
    if (!enc) return 0;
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
    return 1;
}

static BOOL encode_post(HuiMetal *st, id cmd, id target, id src, Scissor sc, PostParams *pp) {
    BOOL blend = pp->mode != 0;
    id pass = MSG0(id, (id)objc_getClass("MTLRenderPassDescriptor"), SEL_("renderPassDescriptor"));
    id color = MSG1(id, MSG0(id, pass, SEL_("colorAttachments")), SEL_("objectAtIndexedSubscript:"), uint64_t, 0ull);
    MTLClearColor none = { 0.0, 0.0, 0.0, 0.0 };
    MSG1(void, color, SEL_("setTexture:"), id, target);
    MSG1(void, color, SEL_("setLoadAction:"), uint64_t, (uint64_t)(blend ? LOAD_LOAD : LOAD_CLEAR));
    MSG1(void, color, SEL_("setStoreAction:"), uint64_t, (uint64_t)STORE_STORE);
    MSG1(void, color, SEL_("setClearColor:"), MTLClearColor, none);
    id enc = MSG1(id, cmd, SEL_("renderCommandEncoderWithDescriptor:"), id, pass);
    if (!enc) return 0;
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
    return 1;
}

// Once vertical blending finishes the horizontal texture is dead. Keep
// the exact composited RGBA in its top rows until a contributor changes.
static BOOL copy_panel(id cmd, id target, id crop, BlurBox b, BOOL restore) {
    typedef struct { uint64_t x, y, z; } Triple;
    typedef void (*Copy)(id, SEL, id, uint64_t, uint64_t, Triple, Triple, id, uint64_t, uint64_t, Triple);
    Triple at = {b.x, b.y, 0}, zero = {0}, size = {b.w, b.h, 1};
    id blit = MSG0(id, cmd, SEL_("blitCommandEncoder"));
    if (!blit) return 0;
    ((Copy)(void *)objc_msgSend)(blit,
        SEL_("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
        restore ? crop : target, 0, 0, restore ? zero : at, size,
        restore ? target : crop, 0, 0, restore ? at : zero);
    MSG0(void, blit, SEL_("endEncoding"));
    return 1;
}

static float word_f32(uint32_t bits) {
    float f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

// The depth buffer always matches the drawable it is paired with.
static id depth_texture_for(HuiMetal *st, id color_tex) {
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
static BOOL set_words(HuiMetal *st, WordStore *store, const uint32_t *words, uint64_t count, BOOL replaced) {
    if (!words && count) return 0;
    uint64_t from = replaced || count < store->held ? 0u : store->held;
    // Independent roots can have equal lengths and edit versions but different atlases.
    if (!st->surface.layer && from && count <= store->capacity &&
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
    if (all->reports) dispatch_release(all->reports);
    free(all);
}

static FrameCopies *make_copies(void) {
    FrameCopies *all = calloc(1, sizeof(FrameCopies));
    if (!all) return NULL;
    atomic_init(&all->refs, 1);
    all->idle = dispatch_semaphore_create(FRAMES_IN_FLIGHT);
    all->reports = dispatch_semaphore_create(1);
    if (!all->idle || !all->reports) {
        release_copies(all);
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
static FrameCopy *take_copy(HuiMetal *st, const uint32_t *words, uint64_t count) {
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

// Background scheduling denial discards the frame without losing the device.
// The callback may outlive its surface. Serialize its short wake with detach.
static void finish_frame(FrameCopies *all, uint64_t generation, BOOL failed, id error,
                         void (*wake)(void *), void *ctx) {
    enum { NOT_PERMITTED = 7 };
    BOOL denied = error && SEND0(int64_t, error, "code") == NOT_PERMITTED &&
        SEND1(BOOL, SEND0(id, error, "domain"), "isEqual:", id, MTLCommandBufferErrorDomain);

    dispatch_semaphore_wait(all->reports, ~0ull);
    if (all->generation == generation && atomic_load(&all->failed) < MAX_FAILED_FRAMES) {
        if (failed) atomic_store(&all->invalidate, 1);
        if (!failed) atomic_store(&all->failed, 0);
        else if (!denied) {
            atomic_fetch_add(&all->failed, 1);
            atomic_store(&all->lost, 1);
            if (wake) wake(ctx);
        }
    }
    dispatch_semaphore_signal(all->reports);
}

static void return_copy_when_done(HuiMetal *st, FrameCopy *copy, id cmd, BOOL presenting) {
    FrameCopies *all = st->frames_out;
    uint64_t generation = all->generation;
    void (*wake)(void *) = presenting ? st->surface.on_lost : NULL;
    void *ctx = st->surface.ctx;
    atomic_fetch_add(&all->refs, 1);
    void (^completed)(id) = ^(id buffer) {
        enum { COMMAND_ERROR = 5 };
        BOOL failed = SEND0(uint64_t, buffer, "status") == COMMAND_ERROR;
        finish_frame(all, generation, failed, failed ? SEND0(id, buffer, "error") : NULL, wake, ctx);
        put_back(all, copy);
        release_copies(all);
    };
    SEND1(void, cmd, "addCompletedHandler:", id, (id)completed);
}

static void commit(HuiMetal *st, id cmd) {
    SEND0(void, cmd, "commit");
    release(&st->last_cmd);
    st->last_cmd = SEND0(id, cmd, "retain");
}

static Presentation exchange_pending(HuiMetal *st, Presentation next) {
    lock_bindings(st);
    Presentation old = st->pending;
    st->pending = next;
    unlock_bindings(st);
    return old;
}

static void discard_pending(Presentation old) {
    if (old.slot) trace_publish(&old.slot->display, old.seq, 0);
    release(&old.drawable);
}

HUI_METAL_API void hui_metal_detach(HuiMetal *st) {
    if (!st || st->detached) return;
    void *pool = objc_autoreleasePoolPush();
    st->detached = true;
    FrameCopies *all = st->frames_out;
    dispatch_semaphore_wait(all->reports, ~0ull);
    ++all->generation;
    atomic_store(&all->lost, 0);
    dispatch_semaphore_signal(all->reports);

    if (st->last_cmd) SEND0(void, st->last_cmd, "waitUntilScheduled");
    release(&st->last_cmd);
    discard_pending(exchange_pending(st, (Presentation){0}));
    release(&st->surface.layer);
    st->surface = (HuiMetalSurface){0};
    for (uint32_t i = 0; i < FRAME_SLOTS; ++i) {
        release_frame(st->frames[i]);
        st->frames[i] = NULL;
    }
    atomic_store(&st->uses_frames, 0);
    release(&st->offscreen_cmd);
    release(&st->offscreen_tex);
    release(&st->depth_tex);
    release_post_targets(st);
    objc_autoreleasePoolPop(pool);
}

HUI_METAL_API int32_t hui_metal_attach(HuiMetal *st, HuiMetalSurface surface) {
    if (!st || !st->detached || !surface.layer || atomic_load(&st->frames_out->failed) >= MAX_FAILED_FRAMES)
        return HUI_METAL_FAILED;
    void *pool = objc_autoreleasePoolPush();
    st->surface = surface;
    st->surface.layer = SEND0(id, surface.layer, "retain");
    SEND1(void, surface.layer, "setDevice:", id, st->device);
    SEND1(void, surface.layer, "setPixelFormat:", uint64_t, (uint64_t)PIXEL_BGRA8_UNORM);
    SEND1(void, surface.layer, "setFramebufferOnly:", BOOL, 0);
    st->detached = false;
    objc_autoreleasePoolPop(pool);
    return 0;
}

HUI_METAL_API void hui_metal_destroy(HuiMetal *st) {
    if (!st) return;
    void *pool = objc_autoreleasePoolPush();
    hui_metal_detach(st);
    trace_release(st->trace);
    if (st->frame_cache) CFRelease(st->frame_cache);
    release(&st->pipe_frames);
    release(&st->frame_sampler);
    release_copies(st->frames_out);
    release(&st->images.buf);
    release(&st->outlines.buf);
    release(&st->post_sampler);
    release(&st->pipe_post_blend);
    release(&st->pipe_post_copy);
    release(&st->depth_alpha);
    release(&st->depth_opaque);
    release(&st->pipe_alpha);
    release(&st->pipe_opaque);
    release(&st->library);
    release(&st->queue);
    release(&st->device);
    free(st);
    objc_autoreleasePoolPop(pool);
}

HUI_METAL_API HuiMetal *hui_metal_create(HuiMetalSurface surface, const uint8_t *metallib_ptr, uint64_t metallib_len) {
    if (metallib_len && !metallib_ptr) return NULL;
    HuiMetal *st = calloc(1, sizeof(*st));
    if (!st) return NULL;
    void *pool = objc_autoreleasePoolPush();
    st->detached = true;
    atomic_init(&st->uses_frames, 0);
    atomic_flag_clear(&st->bindings_lock);
    st->device = MTLCreateSystemDefaultDevice();
    st->queue = SEND0(id, st->device, "newCommandQueue");
    if (st->queue) build_pipelines(st, metallib_ptr, metallib_len);
    st->frames_out = make_copies();
    if (!st->queue || !st->pipe_opaque || !st->frames_out || !set_words(st, &st->outlines, NULL, 0, 0) ||
        !set_words(st, &st->images, NULL, 0, 0)) {
        hui_metal_destroy(st);
        st = NULL;
    } else if (surface.layer) {
        hui_metal_attach(st, surface);
    } else {
        st->detached = false;
    }
    objc_autoreleasePoolPop(pool);
    return st;
}

HUI_METAL_API void hui_metal_trace_begin(HuiMetal *st, uint32_t refresh, uint32_t nominal) {
    if (!st) return;
    if (!st->trace) {
        st->trace = trace_new(st->uploaded_bytes, 0);
        if (!st->trace) return;
    }
    trace_begin(st->trace);
    st->trace->pending[REFRESH_US] = refresh;
    st->trace->pending[NOMINAL_US] = nominal;
}

HUI_METAL_API void hui_metal_trace_input(HuiMetal *st, uint32_t kind, uint64_t time_us) {
    if (st && st->trace) trace_input(st->trace, kind, time_us);
}

HUI_METAL_API void hui_metal_trace_mark(HuiMetal *st, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    if (st && st->trace) trace_mark(st->trace, phase, layout, paint, reuse);
}

HUI_METAL_API void hui_metal_trace_work(HuiMetal *st, uint64_t views, uint64_t glyphs) {
    if (!st || !st->trace) return;
    st->trace->pending[VIEW_CALLS] = views;
    st->trace->pending[SHAPED_GLYPHS] = glyphs;
}

HUI_METAL_API uint32_t hui_metal_input_pending(HuiMetal *st, uint32_t limit_us) {
    return st && trace_input_pending(st->trace, trace_us(), limit_us);
}

HUI_METAL_API void hui_metal_trace_detail(HuiMetal *st, uint32_t kind) {
    if (st && st->trace) trace_detail(st->trace, kind, trace_us());
}

HUI_METAL_API uint32_t hui_metal_trace_read(HuiMetal *st, uint8_t *out, uint64_t cap, uint32_t frozen) {
    return trace_dump(st ? st->trace : NULL, out, cap, frozen);
}

HUI_METAL_API int32_t hui_metal_resize(HuiMetal *st, uint32_t width, uint32_t height) {
    if (!st || !st->surface.layer || !width || !height || width > 16384 || height > 16384)
        return HUI_METAL_FAILED;
    void *pool = objc_autoreleasePoolPush();
    CGSize size = { width, height };
    SEND1(void, st->surface.layer, "setDrawableSize:", CGSize, size);
    objc_autoreleasePoolPop(pool);
    return 0;
}

HUI_METAL_API int32_t hui_metal_upload_outlines(HuiMetal *st, const uint32_t *texels, uint64_t count) {
    void *pool = objc_autoreleasePoolPush();
    BOOL sent = st && set_words(st, &st->outlines, texels, count, 0);
    objc_autoreleasePoolPop(pool);
    return sent ? 0 : HUI_METAL_FAILED;
}

// Packed premultiplied RGBA8 words of ui_core.image.ImageStore, sampled by KIND_IMAGE instances.
HUI_METAL_API int32_t hui_metal_upload_images(HuiMetal *st, const uint32_t *pixels, uint64_t count, uint32_t replaced) {
    void *pool = objc_autoreleasePoolPush();
    BOOL sent = st && set_words(st, &st->images, pixels, count, replaced != 0u);
    objc_autoreleasePoolPop(pool);
    return sent ? 0 : HUI_METAL_FAILED;
}

HUI_METAL_API uint64_t hui_metal_uploaded_bytes(HuiMetal *st) {
    return st ? st->uploaded_bytes : 0u;
}

HUI_METAL_API uint32_t hui_metal_take_lost(HuiMetal *st) {
    return st ? atomic_exchange(&st->frames_out->lost, 0) : 0u;
}

// Encodes one whole frame of the instance stream into `color_tex`.
static BOOL encode_frame(
    HuiMetal *st, id cmd, id color_tex, id depth_tex, id instances,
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

    if (atomic_exchange(&st->frames_out->invalidate, 0)) {
        for (uint64_t i = 0; i < st->panel_count; ++i) st->panels[i].valid = 0;
    }
    if (!ensure_post_targets(st, color_tex, instances_ptr, inst_count, scale_factor)) return 0;

    FrameBuffers bufs = {.outlines = st->outlines.buf, .images = st->images.buf, .instances = instances};
    RetainedFrames held = {0};
    if (inst_count > 0u) bufs.has_frames = capture_frames(st, &bufs.frames, &held);
    Globals g = { .viewport_w = viewport_w, .viewport_h = viewport_h, .scale_factor = scale_factor };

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
    if (st->panel_count) {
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
            if (kind != KIND_BACKDROP_BLUR && kind != KIND_LAYER && kind != KIND_LAYER_END) continue;
        }
        // Flush what came before this marker (or the tail of the stream). A target that has not
        // been drawn into yet gets its clear even when the batch is empty.
        if (i > batch_start || stack_fresh[top]) {
            if (!encode_batch(st, cmd, stack_tex[top], depth_tex, stack_fresh[top],
                              top == 0u ? clear : transparent, &g, &bufs, batch_start, i - batch_start))
                goto failed;
            stack_fresh[top] = 0;
        }
        batch_start = i + 1u;
        if (i == inst_count) break;

        if (kind == KIND_BACKDROP_BLUR) {
            uint64_t index = panel_index++;
            Backdrop *panel = &st->panels[index];
            BlurBox box = panel->box;
            if (!box.w) continue;
            backdrop_update(st->panels, index, instances_ptr, starts[top], i, st->post_w, st->post_h,
                            scale_factor, viewport_w, viewport_h, bg_rgba, resources);
            id texture = st->crops[index];
            if (!panel->hit) {
                PostParams pp = {.origin_x = box.x, .origin_y = box.sy, .scale = scale_factor,
                                 .radius = box.radius, .clip_flags = w[30] & ~15u};
                memcpy(pp.rect, w, 16);
                memcpy(pp.radii, w + 4, 16);
                memcpy(pp.clip, w + 24, 16);
                if (!encode_post(st, cmd, texture, stack_tex[top], (Scissor){0, 0, box.w, box.sh}, &pp))
                    goto failed;
                pp.mode = 1;
                if (!encode_post(st, cmd, stack_tex[top], texture, (Scissor){box.x, box.y, box.w, box.h}, &pp))
                    goto failed;
            }
            if (!copy_panel(cmd, stack_tex[top], texture, box, panel->hit)) goto failed;
        } else if (kind == KIND_LAYER) {
            if (top >= st->post_count) goto failed;
            stack_tex[top + 1u] = st->post_tex[top];
            stack_opacity[top + 1u] = word_f32(w[18]);
            stack_fresh[top + 1u] = 1;
            top += 1u;
            starts[top] = i + 1;
        } else {
            if (!top) goto failed;
            PostParams pp = {.opacity = stack_opacity[top], .mode = 2u};
            if (w[28]) {
                pp.mode = 5u;
                memcpy(pp.rect, w, sizeof(pp.rect));
                memcpy(pp.radii, w + 20, sizeof(pp.radii));
                pp.origin_x = word_f32(w[14]);
                pp.origin_y = word_f32(w[15]);
                pp.scale = scale_factor;
                pp.clip_flags = w[28];
                pp.radius = w[29];
            }
            id layer = stack_tex[top];
            top -= 1u;
            if (!encode_post(st, cmd, stack_tex[top], layer, (Scissor){0}, &pp)) goto failed;
        }
    }
    if (top) goto failed;
    if (bufs.has_frames) {
        void (^done)(id) = ^(id command) {
            (void)command;
            release_retained_frames(&held);
        };
        MSG1(void, cmd, SEL_("addCompletedHandler:"), id, (id)done);
    }
    return 1;

failed:
    release_retained_frames(&held);
    atomic_store(&st->frames_out->invalidate, 1);
    return 0;
}

static BOOL responds(id object, SEL selector) {
    return SEND1(BOOL, object, "respondsToSelector:", SEL, selector);
}

static uint64_t timing_us(id object, SEL selector) {
    if (!responds(object, selector)) return 0;
    double seconds = MSG0(double, object, selector);
    return seconds > 0 ? (uint64_t)(seconds * 1e6) : 0;
}

static void trace_commands(FrameTrace *history, TimingSlot *slot, id cmd) {
    uint64_t seq = slot->row[SEQ];
    atomic_fetch_add_explicit(&history->refs, 2, memory_order_relaxed);
    void (^scheduled)(id) = ^(id buffer) {
        (void)buffer;
        trace_publish(&slot->command[0], seq, trace_us());
        trace_release(history);
    };
    void (^completed)(id) = ^(id buffer) {
        atomic_fetch_sub(&history->in_flight, 1);
        SEL times[] = { SEL_("GPUStartTime"), SEL_("GPUEndTime"), SEL_("kernelStartTime"), SEL_("kernelEndTime") };
        for (unsigned i = 0; i < 4; ++i)
            trace_publish(&slot->command[i+1], seq, timing_us(buffer, times[i]));
        trace_release(history);
    };
    SEND1(void, cmd, "addScheduledHandler:", id, (id)scheduled);
    SEND1(void, cmd, "addCompletedHandler:", id, (id)completed);
}

// Transaction drawables can be discarded unpresented. Register the callback
// only when ownership actually passes to the presenter.
static void trace_presentation(Presentation p) {
    if (!p.slot) return;
    FrameTrace *history = p.history;
    TimingSlot *slot = p.slot;
    uint64_t seq = p.seq, start = p.start;
    atomic_fetch_add_explicit(&history->refs, 1, memory_order_relaxed);
    void (^presented)(id) = ^(id shown) {
        uint64_t display = timing_us(shown, SEL_("presentedTime"));
        trace_publish(&slot->callback, seq, trace_us());
        if (trace_publish(&slot->display, seq, display))
            trace_detect(history, seq, start, display);
        trace_release(history);
    };
    SEND1(void, p.drawable, "addPresentedHandler:", id, (id)presented);
}

HUI_METAL_API void *hui_metal_take_pending_drawable(HuiMetal *st) {
    if (!st) return NULL;
    Presentation p = exchange_pending(st, (Presentation){0});
    trace_presentation(p);
    return p.drawable;
}

HUI_METAL_API int32_t hui_metal_submit_frame(
    HuiMetal *st,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    if (st && st->detached) return HUI_METAL_NOT_SHOWN;
    if (!st || !st->surface.layer || atomic_load(&st->frames_out->failed) >= MAX_FAILED_FRAMES ||
        (!instances_ptr && instances_len) || instances_len % INSTANCE_WORDS) return HUI_METAL_FAILED;

    void *pool = objc_autoreleasePoolPush();
    FrameCopy *copy = take_copy(st, instances_ptr, instances_len);
    if (!copy) {
        objc_autoreleasePoolPop(pool);
        return HUI_METAL_FAILED;
    }
    id layer = st->surface.layer;
    BOOL transaction = st->surface.transaction_present && SEND0(BOOL, layer, "presentsWithTransaction");
    FrameTrace *history = st->trace;
    TimingSlot *slot = trace_frame(history, st->uploaded_bytes);
    if (slot) slot->row[ACQUIRE_START_US] = trace_us();
    id drawable = SEND0(id, layer, "nextDrawable");
    if (slot) slot->row[DRAWABLE_US] = trace_us();
    id color_tex = drawable ? SEND0(id, drawable, "texture") : NULL;
    id depth_tex = color_tex ? depth_texture_for(st, color_tex) : NULL;
    id cmd = depth_tex ? SEND0(id, st->queue, "commandBuffer") : NULL;
    if (!cmd || !encode_frame(st, cmd, color_tex, depth_tex, copy->buf, instances_ptr, instances_len,
                              viewport_w, viewport_h, scale_factor, bg_rgba)) {
        put_back(st->frames_out, copy);
        if (slot) trace_detect(history, slot->row[SEQ], slot->start, trace_us());
        objc_autoreleasePoolPop(pool);
        return cmd ? HUI_METAL_FAILED : HUI_METAL_NOT_SHOWN;
    }

    Presentation p = {.drawable = drawable};
    if (slot) {
        trace_commands(history, slot, cmd);
        bool sync = !st->surface.display_sync_enabled || st->surface.display_sync_enabled(layer);
        slot->row[PRESENTATION_MODE] = !sync ? 2 : transaction ? 3 : 1;
        if (responds(drawable, SEL_("addPresentedHandler:"))) {
            p = (Presentation){drawable, history, slot, slot->row[SEQ], slot->start};
        } else {
            slot->row[PRESENT_RESULT] = PRESENT_UNSEEN;
            trace_publish(&slot->display, slot->row[SEQ], 0);
        }
    }

    return_copy_when_done(st, copy, cmd, 1);
    if (!transaction) {
        trace_presentation(p);
        SEND1(void, cmd, "presentDrawable:", id, drawable);
    }
    trace_commit(history, slot);
    commit(st, cmd);
    if (transaction) {
        SEND0(void, cmd, "waitUntilScheduled");
        if (slot) slot->row[TRANSACTION_READY_US] = trace_us();
        SEND0(id, drawable, "retain");
        discard_pending(exchange_pending(st, p));
    } else if (st->surface.transaction_present) {
        discard_pending(exchange_pending(st, (Presentation){0}));
    }
    objc_autoreleasePoolPop(pool);
    return HUI_METAL_SHOWN;
}

static id offscreen_target(HuiMetal *st, uint64_t width, uint64_t height) {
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

HUI_METAL_API int32_t hui_metal_submit_offscreen(
    HuiMetal *st,
    const uint32_t *instances_ptr, uint64_t instances_len,
    uint32_t width, uint32_t height, float scale_factor, uint32_t bg_rgba)
{
    if (st && st->detached) return HUI_METAL_NOT_SHOWN;
    if (!st || atomic_load(&st->frames_out->failed) >= MAX_FAILED_FRAMES || !width || !height || width > 16384 || height > 16384 ||
        (!instances_ptr && instances_len) || instances_len % INSTANCE_WORDS) return HUI_METAL_FAILED;

    void *pool = objc_autoreleasePoolPush();
    id target = offscreen_target(st, width, height);
    id depth = target ? depth_texture_for(st, target) : NULL;
    id cmd = depth ? MSG0(id, st->queue, SEL_("commandBuffer")) : NULL;
    FrameCopy *copy = cmd ? take_copy(st, instances_ptr, instances_len) : NULL;
    float scale = scale_factor > 0.0f ? scale_factor : 1.0f;
    if (!copy || !encode_frame(st, cmd, target, depth, copy->buf, instances_ptr, instances_len,
                               (float)width / scale, (float)height / scale, scale, bg_rgba)) {
        if (copy) put_back(st->frames_out, copy);
        if (target != st->offscreen_tex) release(&target);
        objc_autoreleasePoolPop(pool);
        return HUI_METAL_FAILED;
    }
    return_copy_when_done(st, copy, cmd, 0);
    commit(st, cmd);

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

HUI_METAL_API int32_t hui_metal_read_frame(HuiMetal *st, uint8_t *rgba, uint64_t len) {
    if (!st || !st->offscreen_cmd || !rgba) return HUI_METAL_FAILED;
    void *pool = objc_autoreleasePoolPush();
    uint64_t width = MSG0(uint64_t, st->offscreen_tex, SEL_("width"));
    uint64_t height = MSG0(uint64_t, st->offscreen_tex, SEL_("height"));
    uint64_t need = width * height * 4u;
    if (len < need) {
        objc_autoreleasePoolPop(pool);
        return HUI_METAL_FAILED;
    }
    MSG0(void, st->offscreen_cmd, SEL_("waitUntilCompleted"));
    if (MSG0(uint64_t, st->offscreen_cmd, SEL_("status")) != 4ull) {
        objc_autoreleasePoolPop(pool);
        return HUI_METAL_FAILED;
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
