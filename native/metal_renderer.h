// Serialize submissions and lifecycle changes on the render thread. A single
// producer may map/unmap frames concurrently with submissions, never teardown.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HUI_METAL_API
#define HUI_METAL_API extern
#endif

typedef struct HuiMetal HuiMetal;

typedef struct {
    void *layer; // CAMetalLayer, retained until detach
    void (*on_lost)(void *ctx); // completion-thread wake only, never reenter the renderer
    void *ctx;
    bool transaction_present; // hand off when layer.presentsWithTransaction is true
    bool (*display_sync_enabled)(void *layer); // optional trace input, defaults to true
} HuiMetalSurface;

enum { HUI_METAL_SHOWN = 0, HUI_METAL_NOT_SHOWN = 1, HUI_METAL_FAILED = -1 };

// Empty surface selects offscreen rendering. Empty metallib selects embedded source.
HUI_METAL_API HuiMetal *hui_metal_create(HuiMetalSurface surface, const uint8_t *metallib, uint64_t len);
HUI_METAL_API void hui_metal_destroy(HuiMetal *gpu);

// Quiesce submissions and producers before detach. It waits until the last
// command is scheduled, drops layer, callbacks and live video, and retains both
// stores. Both submits return NOT_SHOWN while detached. Attach returns 0 with
// stores intact. A persistent GPU failure requires a new renderer.
HUI_METAL_API void hui_metal_detach(HuiMetal *gpu);
HUI_METAL_API int32_t hui_metal_attach(HuiMetal *gpu, HuiMetalSurface surface);
// Set the exact drawable extent in pixels. Submitting a frame never resizes it.
HUI_METAL_API int32_t hui_metal_resize(HuiMetal *gpu, uint32_t width_px, uint32_t height_px);
HUI_METAL_API int32_t hui_metal_upload_outlines(HuiMetal *gpu, const uint32_t *texels, uint64_t len);
HUI_METAL_API int32_t hui_metal_upload_images(HuiMetal *gpu, const uint32_t *pixels, uint64_t len, uint32_t replaced);
HUI_METAL_API uint64_t hui_metal_uploaded_bytes(HuiMetal *gpu);
HUI_METAL_API int32_t hui_metal_submit_frame(HuiMetal *gpu, const uint32_t *instances,
    uint64_t len, float viewport_w, float viewport_h, float scale, uint32_t bg_rgba);
// Transfers ownership of one retained drawable to the transaction's presenter.
HUI_METAL_API void *hui_metal_take_pending_drawable(HuiMetal *gpu);
HUI_METAL_API uint32_t hui_metal_take_lost(HuiMetal *gpu);
HUI_METAL_API int32_t hui_metal_submit_offscreen(HuiMetal *gpu, const uint32_t *instances,
    uint64_t len, uint32_t width, uint32_t height, float scale, uint32_t bg_rgba);
HUI_METAL_API int32_t hui_metal_read_frame(HuiMetal *gpu, uint8_t *rgba, uint64_t len);

// A successful mapping retains the CVPixelBuffer until replacement or removal.
HUI_METAL_API uint32_t hui_metal_map_frame(HuiMetal *gpu, uint32_t channel, uint32_t base, uint32_t dims,
    void *pixels, uint32_t width, uint32_t height);
HUI_METAL_API uint32_t hui_metal_unmap_frame(HuiMetal *gpu, uint32_t channel);

HUI_METAL_API void hui_metal_trace_begin(HuiMetal *gpu, uint32_t refresh_us, uint32_t nominal_us);
HUI_METAL_API void hui_metal_trace_input(HuiMetal *gpu, uint32_t kind, uint64_t time_us);
HUI_METAL_API void hui_metal_trace_mark(HuiMetal *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse);
HUI_METAL_API void hui_metal_trace_work(HuiMetal *gpu, uint64_t views, uint64_t glyphs);
HUI_METAL_API uint32_t hui_metal_input_pending(HuiMetal *gpu, uint32_t limit_us);
HUI_METAL_API void hui_metal_trace_detail(HuiMetal *gpu, uint32_t kind);
HUI_METAL_API uint32_t hui_metal_trace_read(HuiMetal *gpu, uint8_t *out, uint64_t cap, uint32_t frozen);

#ifdef __cplusplus
}
#endif
