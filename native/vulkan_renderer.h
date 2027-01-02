// Vulkan 1.1 draw core. Serialize all calls on the render thread.
#pragma once

#include <stdint.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HUI_VULKAN_API
#define HUI_VULKAN_API extern
#endif

typedef struct HuiVulkan HuiVulkan;

// The callback can be invoked again on surface loss. Keep display and window
// alive through detach or destroy. The renderer owns the returned VkSurfaceKHR.
typedef struct {
    const char *extension;
    void *display;
    void *window;
    VkResult (*create)(VkInstance, void *display, void *window, VkSurfaceKHR *);
    VkBool32 prefer_mailbox; // FIFO unless requested and available
} HuiVulkanSurface;

enum { HUI_VULKAN_RETAINED = 0, HUI_VULKAN_REUPLOAD = 1 };
enum { HUI_VULKAN_SHOWN = 0, HUI_VULKAN_NOT_SHOWN = 1 };

// An empty surface selects permanent offscreen mode. Empty shaders select the
// embedded pair. Custom shader bytes are copied before this call returns.
HUI_VULKAN_API HuiVulkan *hui_vulkan_create(HuiVulkanSurface surface,
    const uint8_t *vert, uint64_t vert_len, const uint8_t *frag, uint64_t frag_len);
HUI_VULKAN_API void hui_vulkan_destroy(HuiVulkan *gpu);

// Detach waits for in-flight work and drops all borrowed handles and callbacks.
// It is idempotent. Detached submits return NOT_SHOWN without trying to recover.
HUI_VULKAN_API void hui_vulkan_detach(HuiVulkan *gpu);
// Attach a new window to a detached renderer using the original extension.
// RETAINED preserves uploads. REUPLOAD requires both stores before the next
// frame. Negative means failure and the new surface has not been retained.
HUI_VULKAN_API int32_t hui_vulkan_attach(HuiVulkan *gpu, HuiVulkanSurface surface);

HUI_VULKAN_API int32_t hui_vulkan_resize(HuiVulkan *gpu, uint32_t width, uint32_t height);
HUI_VULKAN_API int32_t hui_vulkan_upload_outlines(HuiVulkan *gpu, const uint32_t *texels, uint64_t len);
HUI_VULKAN_API int32_t hui_vulkan_upload_images(HuiVulkan *gpu,
    const uint32_t *pixels, uint64_t len, const uint64_t *edited, uint64_t edited_len);
HUI_VULKAN_API uint64_t hui_vulkan_uploaded_bytes(HuiVulkan *gpu);
// SHOWN includes successful offscreen submission. On NOT_SHOWN keep the frame
// due and resubmit both stores before retrying. Negative ends submission to
// this window. Call detach before attach even if recovery already detached it.
HUI_VULKAN_API int32_t hui_vulkan_submit_frame(HuiVulkan *gpu, const uint32_t *instances,
    uint64_t len, float viewport_w, float viewport_h, float scale_factor, uint32_t bg_rgba);
HUI_VULKAN_API int32_t hui_vulkan_read_frame(HuiVulkan *gpu, uint8_t *rgba, uint64_t len);
HUI_VULKAN_API int32_t hui_vulkan_make_room(HuiVulkan *gpu);
HUI_VULKAN_API uint64_t hui_vulkan_drawn_ns(HuiVulkan *gpu);
HUI_VULKAN_API uint32_t hui_vulkan_describe(HuiVulkan *gpu, uint8_t *out, uint64_t cap);

HUI_VULKAN_API int32_t hui_vulkan_trace_run(HuiVulkan *gpu, uint64_t frames, uint32_t alone);
HUI_VULKAN_API void hui_vulkan_trace_shown(HuiVulkan *gpu, uint64_t seq, uint64_t display,
    uint64_t callback, uint64_t refresh, uint64_t nominal);
HUI_VULKAN_API uint64_t hui_vulkan_trace_begin(HuiVulkan *gpu, uint32_t seen);
HUI_VULKAN_API void hui_vulkan_trace_input(HuiVulkan *gpu, uint32_t kind, uint64_t time_us);
HUI_VULKAN_API uint64_t hui_vulkan_trace_next(HuiVulkan *gpu);
HUI_VULKAN_API void hui_vulkan_trace_mark(HuiVulkan *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse);
HUI_VULKAN_API void hui_vulkan_trace_work(HuiVulkan *gpu, uint64_t views, uint64_t glyphs);
HUI_VULKAN_API void hui_vulkan_trace_detail(HuiVulkan *gpu, uint32_t kind);
HUI_VULKAN_API uint64_t hui_vulkan_trace_size(HuiVulkan *gpu);
HUI_VULKAN_API uint32_t hui_vulkan_trace_read(HuiVulkan *gpu, uint8_t *out, uint64_t cap, uint32_t frozen);

#ifdef __cplusplus
}
#endif
