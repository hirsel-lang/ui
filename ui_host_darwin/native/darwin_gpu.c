// AppKit adapter. The shared renderer has internal linkage in this FFI-3 object.
#define HUI_METAL_API static inline
#include "../../native/metal_renderer.c"
#include "hdarg_abi.h"

HIRSEL_ABI_TEXT

typedef struct DarwinGpu {
    struct DarwinGpu *next;
    atomic_uint refs;
    HuiMetal *renderer;
    id layer;
    uint32_t width, height;
    float scale;
} DarwinGpu;

// Only the window pump and video plugins look up a renderer by its layer.
// Hold a reference across those calls, never the registry lock.
static atomic_flag layers_lock = ATOMIC_FLAG_INIT;
static DarwinGpu *layers;

static void lock_layers(void) {
    while (atomic_flag_test_and_set_explicit(&layers_lock, memory_order_acquire)) {}
}

static void unlock_layers(void) {
    atomic_flag_clear_explicit(&layers_lock, memory_order_release);
}

static DarwinGpu *acquire_layer_gpu(id layer) {
    lock_layers();
    DarwinGpu *st = layers;
    while (st && st->layer != layer) st = st->next;
    if (st) atomic_fetch_add(&st->refs, 1);
    unlock_layers();
    return st;
}

static void release_gpu(DarwinGpu *st) {
    if (st && atomic_fetch_sub(&st->refs, 1) == 1) {
        hui_metal_destroy(st->renderer);
        free(st);
    }
}

static HuiMetal *renderer(DarwinGpu *st) {
    return st ? st->renderer : NULL;
}

__attribute__((visibility("hidden"))) void *hdarg_take_pending_drawable(void *layer) {
    DarwinGpu *st = acquire_layer_gpu(layer);
    void *drawable = hui_metal_take_pending_drawable(renderer(st));
    release_gpu(st);
    return drawable;
}

__attribute__((visibility("hidden"))) uint32_t hdarg_map_frame(id layer, uint32_t channel, uint32_t base,
                                uint32_t dims, void *pixels, uint32_t w, uint32_t h) {
    DarwinGpu *st = acquire_layer_gpu(layer);
    uint32_t mapped = hui_metal_map_frame(renderer(st), channel, base, dims, pixels, w, h);
    release_gpu(st);
    return mapped;
}

__attribute__((visibility("hidden"))) uint32_t hdarg_unmap_frame(id layer, uint32_t channel) {
    DarwinGpu *st = acquire_layer_gpu(layer);
    uint32_t removed = hui_metal_unmap_frame(renderer(st), channel);
    release_gpu(st);
    return removed;
}

static void wake_on_loss(void *ctx) {
    (void)ctx;
    hdarg_wake_pump((uint64_t)(uintptr_t)SEND0(id, objc_getClass("NSApplication"), "sharedApplication"));
}

static bool display_sync_enabled(void *layer) {
    return SEND0(BOOL, layer, "displaySyncEnabled");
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

static int32_t fit_drawable(DarwinGpu *st, uint32_t w, uint32_t h, float scale, BOOL tracking) {
    if (tracking && scale == st->scale) {
        w = tracking_extent(st->width, w, scale);
        h = tracking_extent(st->height, h, scale);
    }
    if (st->width == w && st->height == h && st->scale == scale) return 0;
    double width = (double)w * scale, height = (double)h * scale;
    if (width > 16384 || height > 16384) return -1;
    int32_t rc = hui_metal_resize(st->renderer, (uint32_t)(width + 0.5), (uint32_t)(height + 0.5));
    if (rc) return rc;
    st->width = w;
    st->height = h;
    st->scale = scale;
    return 0;
}

void *hdarg_create(uint64_t metal_layer_ptr, uint32_t width, uint32_t height,
                   const uint8_t *metallib_ptr, uint64_t metallib_len) {
    DarwinGpu *st = calloc(1, sizeof(*st));
    if (!st) return NULL;
    atomic_init(&st->refs, 1);
    st->layer = (id)(uintptr_t)metal_layer_ptr;
    HuiMetalSurface surface = {.layer = st->layer, .on_lost = wake_on_loss,
        .transaction_present = true, .display_sync_enabled = display_sync_enabled};
    st->renderer = hui_metal_create(surface, metallib_ptr, metallib_len);
    if (!st->renderer || (st->layer && fit_drawable(st, width ? width : 800, height ? height : 600, 2, 0))) {
        release_gpu(st);
        return NULL;
    }
    if (st->layer) {
        lock_layers();
        st->next = layers;
        layers = st;
        unlock_layers();
    }
    return st;
}

void hdarg_destroy(void *gpu) {
    DarwinGpu *st = gpu;
    if (st && st->layer) {
        lock_layers();
        DarwinGpu **link = &layers;
        while (*link && *link != st) link = &(*link)->next;
        if (*link) *link = st->next;
        unlock_layers();
    }
    release_gpu(st);
}

int32_t hdarg_resize(void *gpu, uint32_t width, uint32_t height, float scale) {
    DarwinGpu *st = gpu;
    if (!st) return -1;
    if (!st->layer) return 0;
    return fit_drawable(st, width ? width : 1, height ? height : 1, scale > 0 ? scale : 1,
                        SEND0(BOOL, st->layer, "presentsWithTransaction"));
}

int32_t hdarg_submit_frame(void *gpu, const uint32_t *words, uint64_t count,
                           float viewport_w, float viewport_h, float scale, uint32_t bg) {
    DarwinGpu *st = gpu;
    if (!st || !st->layer || viewport_w >= 0x1p32f || viewport_h >= 0x1p32f) return -1;
    BOOL tracking = SEND0(BOOL, st->layer, "presentsWithTransaction");
    uint32_t w = viewport_w >= 1 ? (uint32_t)viewport_w : 1;
    uint32_t h = viewport_h >= 1 ? (uint32_t)viewport_h : 1;
    if (scale > 0 && fit_drawable(st, w, h, scale, tracking)) return -1;
    // Tracking can allocate extra pixels. Use the full surface as the viewport.
    return hui_metal_submit_frame(st->renderer, words, count,
        tracking ? (float)st->width : viewport_w, tracking ? (float)st->height : viewport_h, scale, bg);
}

int32_t hdarg_submit_offscreen(void *gpu, const uint32_t *words, uint64_t count,
                               uint32_t width, uint32_t height, float scale, uint32_t bg) {
    return hui_metal_submit_offscreen(renderer(gpu), words, count, width, height, scale, bg);
}

int32_t hdarg_read_back(void *gpu, uint8_t *rgba, uint64_t len) {
    return hui_metal_read_frame(renderer(gpu), rgba, len);
}

int32_t hdarg_upload_outlines(void *gpu, const uint32_t *texels, uint64_t len) {
    return hui_metal_upload_outlines(renderer(gpu), texels, len);
}

int32_t hdarg_upload_images(void *gpu, const uint32_t *pixels, uint64_t len, uint32_t replaced) {
    return hui_metal_upload_images(renderer(gpu), pixels, len, replaced);
}

uint32_t hdarg_take_lost(void *gpu) {
    return hui_metal_take_lost(renderer(gpu));
}

void hdarg_trace_begin(void *gpu, const uint32_t *events, uint64_t words, uint64_t count, uint64_t refresh) {
    if ((!events && count) || count > words / 8) return;
    HuiMetal *st = renderer(gpu);
    hui_metal_trace_begin(st, (uint32_t)refresh, refresh >> 32);
    for (uint64_t i = 0; i < count; ++i) {
        const uint32_t *ev = events + 8 * i;
        hui_metal_trace_input(st, ev[0], ((uint64_t)ev[7] << 32) | ev[6]);
    }
}

void hdarg_trace_mark(void *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    hui_metal_trace_mark(renderer(gpu), phase, layout, paint, reuse);
}

void hdarg_trace_work(void *gpu, uint64_t views, uint64_t glyphs) {
    hui_metal_trace_work(renderer(gpu), views, glyphs);
}

uint32_t hdarg_input_pending(void *gpu, uint32_t limit_us) {
    return hui_metal_input_pending(renderer(gpu), limit_us);
}

void hdarg_trace_detail(void *gpu, uint32_t kind) {
    hui_metal_trace_detail(renderer(gpu), kind);
}

uint32_t hdarg_trace_read(void *gpu, uint8_t *out, uint64_t cap, uint32_t frozen) {
    return hui_metal_trace_read(renderer(gpu), out, cap, frozen);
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
