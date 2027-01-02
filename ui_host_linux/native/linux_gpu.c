// Wayland adapter for the Linux host's hling ABI. The archive is one FFI-3
// object, so the shared implementation has internal linkage here.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#define HUI_VULKAN_API static inline
#include "../../native/vulkan_renderer.c"
#include <vulkan/vulkan_wayland.h>
#include <unistd.h>
#include "hling_abi.h"

HIRSEL_ABI_TEXT

static VkResult create_wayland_surface(VkInstance instance, void *display,
                                       void *window, VkSurfaceKHR *surface) {
    PFN_vkCreateWaylandSurfaceKHR create =
        (PFN_vkCreateWaylandSurfaceKHR)vkGetInstanceProcAddr(instance, "vkCreateWaylandSurfaceKHR");
    if (!create) return VK_ERROR_SURFACE_LOST_KHR;
    VkWaylandSurfaceCreateInfoKHR info = {0};
    info.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
    info.display = display;
    info.surface = window;
    return create(instance, &info, NULL, surface);
}

void *hling_create(
    uint64_t wl_display_ptr, uint64_t wl_surface_ptr,
    const uint8_t *vert_spv_ptr, uint64_t vert_spv_len,
    const uint8_t *frag_spv_ptr, uint64_t frag_spv_len)
{
    HuiVulkanSurface surface = {0};
    if (wl_surface_ptr) {
        surface.extension = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
        surface.display = (void *)(uintptr_t)wl_display_ptr;
        surface.window = (void *)(uintptr_t)wl_surface_ptr;
        surface.create = create_wayland_surface;
        surface.prefer_mailbox = VK_TRUE;
    }
    return hui_vulkan_create(surface, vert_spv_ptr, vert_spv_len, frag_spv_ptr, frag_spv_len);
}

// Wayland presentation records are five 64-bit words per frame.
void hling_trace_shown(void *gpu, const uint64_t *shown, uint64_t words, uint64_t count) {
    if (count > words / 5u) return;
    for (; count; count--, shown += 5)
        hui_vulkan_trace_shown(gpu, shown[0], shown[1], shown[2], shown[3], shown[4]);
}

void hling_trace_begin(void *gpu, const uint32_t *events, uint64_t words, uint64_t count, uint32_t seen) {
    if (count > words / 8u) return;
    uint64_t now = hui_vulkan_trace_begin(gpu, seen);
    if (!now) return;
    uint64_t now_ms = now / 1000u;
    for (uint64_t i = 0; i < count; i++) {
        const uint32_t *ev = events + 8u * i;
        // libinput uses CLOCK_MONOTONIC milliseconds. Ignore timestamps from
        // another epoch and account for wrap of the 32-bit event clock.
        uint32_t age = (uint32_t)now_ms - ev[6];
        hui_vulkan_trace_input(gpu, ev[0], ev[6] && age < 5000u ? (now_ms - age) * 1000u : 0u);
    }
}

void hling_destroy(void *gpu) {
    hui_vulkan_destroy(gpu);
}

int32_t hling_resize(void *gpu, uint32_t width, uint32_t height) {
    return hui_vulkan_resize(gpu, width, height);
}

int32_t hling_upload_outlines(void *gpu, const uint32_t *texels_ptr, uint64_t texels_len) {
    return hui_vulkan_upload_outlines(gpu, texels_ptr, texels_len);
}

int32_t hling_upload_images(
    void *gpu, const uint32_t *pixels_ptr, uint64_t pixels_len, const uint64_t *edited_ptr, uint64_t edited_len
) {
    return hui_vulkan_upload_images(gpu, pixels_ptr, pixels_len, edited_ptr, edited_len);
}

uint64_t hling_uploaded_bytes(void *gpu) {
    return hui_vulkan_uploaded_bytes(gpu);
}

int32_t hling_submit_frame(
    void *gpu,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba) {
    return hui_vulkan_submit_frame(gpu, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
}

int32_t hling_trace_run(void *gpu, uint64_t frames, uint32_t alone) {
    return hui_vulkan_trace_run(gpu, frames, alone);
}

uint64_t hling_trace_next(void *gpu) {
    return hui_vulkan_trace_next(gpu);
}

void hling_trace_mark(void *gpu, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    hui_vulkan_trace_mark(gpu, phase, layout, paint, reuse);
}

void hling_trace_work(void *gpu, uint64_t views, uint64_t glyphs) {
    hui_vulkan_trace_work(gpu, views, glyphs);
}

void hling_trace_detail(void *gpu, uint32_t kind) {
    hui_vulkan_trace_detail(gpu, kind);
}

uint64_t hling_trace_size(void *gpu) {
    return hui_vulkan_trace_size(gpu);
}

uint32_t hling_trace_read(void *gpu, uint8_t *out, uint64_t cap, uint32_t frozen) {
    return hui_vulkan_trace_read(gpu, out, cap, frozen);
}

int32_t hling_read_frame(void *gpu, uint8_t *out_rgba_ptr, uint64_t out_rgba_len) {
    return hui_vulkan_read_frame(gpu, out_rgba_ptr, out_rgba_len);
}

int32_t hling_make_room(void *gpu) {
    return hui_vulkan_make_room(gpu);
}

uint64_t hling_drawn_ns(void *gpu) {
    return hui_vulkan_drawn_ns(gpu);
}

uint32_t hling_describe(void *gpu, uint8_t *out, uint64_t cap) {
    return hui_vulkan_describe(gpu, out, cap);
}

int32_t hling_wake_pump(uint64_t wake_fd) {
    int fd = (int)(uint32_t)wake_fd;
    if (fd < 0) return -1;
    uint64_t one = 1u;
    ssize_t rc = write(fd, &one, sizeof(one));
    return (rc == (ssize_t)sizeof(one)) ? 0 : -1;
}
