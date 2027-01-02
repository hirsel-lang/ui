// Runs without a window or an application on macOS and the iOS simulator.
#include <assert.h>
#include "metal_renderer.c"

static void wake(void *ctx) {
    ++*(unsigned *)ctx;
}

static void test_errors(HuiMetal *gpu, HuiMetalSurface surface, uint64_t stale) {
    FrameCopies *all = gpu->frames_out;
    unsigned *wakes = surface.ctx;
    id denied = SEND3(id, objc_getClass("NSError"), "errorWithDomain:code:userInfo:",
                      id, MTLCommandBufferErrorDomain, int64_t, 7, id, NULL);
    id failure = SEND3(id, objc_getClass("NSError"), "errorWithDomain:code:userInfo:",
                       id, ns("other.domain"), int64_t, 7, id, NULL);
    assert(denied && failure);
    finish_frame(all, stale, 1, failure, wake, wakes);
    assert(!*wakes && !hui_metal_take_lost(gpu) && !atomic_load(&all->failed));
    for (unsigned i = 0; i <= MAX_FAILED_FRAMES; ++i)
        finish_frame(all, all->generation, 1, denied, wake, wakes);
    assert(!*wakes && !hui_metal_take_lost(gpu) && !atomic_load(&all->failed));
    assert(atomic_load(&all->invalidate));
    finish_frame(all, all->generation, 1, failure, wake, wakes);
    assert(*wakes == 1 && hui_metal_take_lost(gpu) && !hui_metal_take_lost(gpu));
    finish_frame(all, all->generation, 0, NULL, wake, wakes);
    assert(!atomic_load(&all->failed));
    for (unsigned i = 0; i < MAX_FAILED_FRAMES; ++i)
        finish_frame(all, all->generation, 1, NULL, wake, wakes);
    // A late successful completion and even rebinding cannot revive this device.
    finish_frame(all, all->generation, 0, NULL, wake, wakes);
    assert(*wakes == 1 + MAX_FAILED_FRAMES && hui_metal_take_lost(gpu));
    assert(hui_metal_submit_frame(gpu, NULL, 0, 4, 4, 1, 0) == HUI_METAL_FAILED);
    assert(hui_metal_submit_offscreen(gpu, NULL, 0, 4, 4, 1, 0) == HUI_METAL_FAILED);
    hui_metal_detach(gpu);
    assert(hui_metal_attach(gpu, surface) == HUI_METAL_FAILED);
}

static void sample_image(HuiMetal *gpu, uint32_t expected) {
    union { uint32_t u[32]; float f[32]; } image = {0};
    image.f[2] = image.f[3] = image.f[26] = image.f[27] = 4;
    image.f[8] = image.f[9] = image.f[10] = image.f[11] = 1;
    image.u[17] = 7; // KIND_IMAGE
    image.f[22] = image.f[23] = 1;
    image.u[28] = 1;
    image.u[29] = (1u << 16) | 1u;
    uint32_t pixels[16];
    assert(!hui_metal_submit_offscreen(gpu, image.u, 32, 4, 4, 1, 0));
    assert(!hui_metal_read_frame(gpu, (uint8_t *)pixels, sizeof(pixels)));
    for (size_t i = 0; i < 16; ++i) assert(pixels[i] == expected);
}

int main(void) {
    void *pool = objc_autoreleasePoolPush();
    unsigned wakes = 0;
    id layer = SEND0(id, objc_getClass("CAMetalLayer"), "layer");
    HuiMetalSurface surface = {.layer = layer, .transaction_present = true, .on_lost = wake, .ctx = &wakes};
    HuiMetal *gpu = hui_metal_create(surface, NULL, 0);
    assert(gpu && layer && hui_metal_attach(gpu, surface) == HUI_METAL_FAILED);
    assert(!hui_metal_resize(gpu, 97, 63));
    uint32_t atlas[] = {0, 0xff00ff00u}, outlines[] = {0, 1, 2, 3};
    assert(!hui_metal_upload_images(gpu, atlas, 2, 0));
    assert(!hui_metal_upload_outlines(gpu, outlines, 4));
    sample_image(gpu, atlas[1]);
    uint64_t uploaded = hui_metal_uploaded_bytes(gpu);
    id images = gpu->images.buf, curves = gpu->outlines.buf;
    uint64_t stale = gpu->frames_out->generation;

    // Exact pixel size comes from the surface, even for fractional point sizes.
    hui_metal_trace_begin(gpu, 16667, 8333);
    hui_metal_trace_input(gpu, 1, trace_us());
    assert(!hui_metal_submit_frame(gpu, NULL, 0, 48.5f, 31.5f, 2, 0xff00ffff));
    assert(!hui_metal_take_pending_drawable(gpu));
    CGSize size = SEND0(CGSize, layer, "drawableSize");
    assert(size.width == 97 && size.height == 63);
    TimingSlot *first = trace_slot(gpu->trace, 1);
    assert(first->row[INPUT_COUNT] == 1 && first->row[REFRESH_US] == 16667 && first->row[NOMINAL_US] == 8333);
    if (first->row[PRESENT_RESULT] == PRESENT_UNSEEN) {
        assert(!hui_metal_input_pending(gpu, UINT32_MAX));
        assert(!atomic_load(&first->display));
    }
    printf("Metal presentation callbacks %s\n", first->row[PRESENT_RESULT] == PRESENT_UNSEEN ? "unavailable" : "available");

    SEND1(void, layer, "setPresentsWithTransaction:", BOOL, 1);
    assert(!hui_metal_submit_frame(gpu, NULL, 0, 48.5f, 31.5f, 2, 0));
    id pending = gpu->pending.drawable;
    assert(pending);
    assert(!hui_metal_submit_frame(gpu, NULL, 0, 48.5f, 31.5f, 2, 0));
    assert(gpu->pending.drawable && gpu->pending.drawable != pending);
    assert(!atomic_load(&trace_slot(gpu->trace, 2)->display));
    id drawable = hui_metal_take_pending_drawable(gpu);
    assert(drawable && !hui_metal_take_pending_drawable(gpu));
    SEND0(void, drawable, "present");
    release(&drawable);
    assert(!hui_metal_submit_frame(gpu, NULL, 0, 48.5f, 31.5f, 2, 0));
    assert(gpu->pending.drawable);
    hui_metal_detach(gpu);
    hui_metal_detach(gpu);
    assert(!hui_metal_take_pending_drawable(gpu));
    assert(!gpu->last_cmd && !gpu->surface.layer && !gpu->surface.ctx && !gpu->offscreen_tex);
    assert(hui_metal_submit_frame(gpu, NULL, 0, 4, 4, 1, 0) == HUI_METAL_NOT_SHOWN);
    assert(hui_metal_submit_offscreen(gpu, NULL, 0, 4, 4, 1, 0) == HUI_METAL_NOT_SHOWN);
    assert(hui_metal_attach(gpu, (HuiMetalSurface){0}) == HUI_METAL_FAILED);
    surface.layer = SEND0(id, objc_getClass("CAMetalLayer"), "layer");
    assert(surface.layer != layer && !hui_metal_attach(gpu, surface));
    assert(!hui_metal_resize(gpu, 71, 41));
    assert(gpu->images.buf == images && gpu->outlines.buf == curves && hui_metal_uploaded_bytes(gpu) == uploaded);
    assert(!hui_metal_submit_frame(gpu, NULL, 0, 71, 41, 1, 0));
    sample_image(gpu, atlas[1]);
    uint8_t trace[8192];
    assert(hui_metal_trace_read(gpu, trace, sizeof(trace), 0));
    assert(!wakes && !hui_metal_take_lost(gpu));
    test_errors(gpu, surface, stale);
    hui_metal_destroy(gpu);
    objc_autoreleasePoolPop(pool);
    puts("Metal lifecycle, transaction, trace, stores and loss OK");
    return 0;
}
