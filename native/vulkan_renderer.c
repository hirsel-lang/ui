// Shared Vulkan 1.1 renderer. The platform supplies only surface creation.
// Keep pipelines for the active attachment formats, framebuffers for the
// lifetime of their views, and two independent uploads and depth images.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "vulkan_renderer.h"
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "instance_runs.h"
#include "../hosts/frame_trace.h"
#include "shader_spv_embedded.h"

#define KIND_BACKDROP_BLUR 11u
#define KIND_CARD_FIELD    12u
#define KIND_LAYER         8u
#define KIND_LAYER_END     9u
#define FLAG_OPAQUE 1u // of a record's word 30
#define MAX_LAYER_DEPTH    4u

#include "backdrop.h"

typedef struct {
    uint32_t instances, outlines, images;
    float viewport_w, viewport_h, scale_factor;
    uint32_t reverse_base;
} PushGlobals;

_Static_assert(sizeof(PushGlobals) == 28, "scene_vulkan push layout");

typedef struct {
    uint32_t src, taps;
    float src_w, src_h;
    float rect[4];
    float radii[4];
    float origin_x, origin_y;
    float scale, opacity;
    uint32_t mode;
    uint32_t inset;
    uint32_t clip_flags;
    uint32_t radius;
    float clip[4];
} PostParams;

_Static_assert(sizeof(PostParams) == 96, "post_vulkan push layout");

#define MAX_FRAMES_IN_FLIGHT 2u
#define MAX_SWAPCHAIN_IMAGES 16u
#define ACQUIRE_TIMEOUT_NS 100000000ull
// Surfaces or devices lost without a frame shown in between before giving up.
#define MAX_LOSSES 3u

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void *mapped;
    VkDeviceSize capacity;
} MappedBuffer;

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkFramebuffer frames[MAX_FRAMES_IN_FLIGHT];
    VkDescriptorSet desc_set;
    VkExtent2D extent;
} OffscreenTarget;

// A buffer that only grows at its end: its first `held` words are the caller's.
typedef struct {
    MappedBuffer buf;
    uint64_t held;
} AppendBuffer;

// Everything one frame in flight owns. `retired` is signalled when its submission is done; until
// then none of it may be written.
typedef struct {
    VkDescriptorSet desc_set;
    VkCommandBuffer cmd;
    VkSemaphore img_avail;
    VkFence retired;
    MappedBuffer instances;
    uint32_t *shadow; // the first `held` words of `instances`
    uint64_t held;
    VkQueryPool stamps; // when the GPU began and ended the frame, if that can be told
    uint64_t traced;    // the recorder's number of the frame being drawn, or 0
    VkBool32 untold;    // `stamps` are of a windowless frame nobody has asked about
} FrameSlot;

typedef struct {
    const uint32_t *words;
    size_t len;
} Spirv;

struct HuiVulkan {
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice phys;
    uint32_t queue_family;
    VkPhysicalDeviceMemoryProperties mem_props;
    HuiVulkanSurface platform;
    char extension[VK_MAX_EXTENSION_NAME_SIZE]; // empty only for offscreen use
    PFN_vkGetPhysicalDeviceFormatProperties pfn_format_props;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR pfn_surface_support;
    uint32_t width;
    uint32_t height;
    Spirv vert_spv;
    Spirv frag_spv;
    uint32_t losses;
    uint64_t uploaded_bytes;
    FrameTrace *trace;
    TimingSlot *timing; // of the frame being submitted
    // The compositor's last word on the screen's pace, and when it came.
    uint64_t refresh_us, nominal_us, refresh_at_us;
    // How to read the GPU's clock. No bits: it cannot be related to the processor's.
    uint32_t stamp_bits;
    float stamp_ns;
    PFN_vkDestroyInstance pfn_destroy_instance;
    PFN_vkDestroySurfaceKHR pfn_destroy_surface;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR pfn_surf_caps;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR pfn_surf_fmts;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR pfn_surf_modes;

    // From here on everything belongs to the device and is cleared along with it.
    VkDevice device;
    VkQueue queue;

    VkSwapchainKHR swapchain;
    VkPresentModeKHR present_mode;
    VkBool32 swap_stale; // still usable, but no longer what the surface wants
    VkBool32 driver_properties;
    VkFormat depth_format;
    VkFormat swap_format;   // UNORM where the shaders blend display-space bytes
    VkFormat surface_format;
    VkBool32 copy_present;
    VkColorSpaceKHR swap_color_space;
    VkRenderPass clear_pass, load_pass, copy_pass;
    VkFramebuffer swap_frames[MAX_SWAPCHAIN_IMAGES][MAX_FRAMES_IN_FLIGHT];
    VkExtent2D swap_extent;
    VkImage swap_images[MAX_SWAPCHAIN_IMAGES];
    VkImageView swap_views[MAX_SWAPCHAIN_IMAGES];
    // Per image: presentation still waits on it after the frame's slot has been reused.
    VkSemaphore render_done[MAX_SWAPCHAIN_IMAGES];

    VkImage depth_image[MAX_FRAMES_IN_FLIGHT];
    VkDeviceMemory depth_mem[MAX_FRAMES_IN_FLIGHT];
    VkImageView depth_view[MAX_FRAMES_IN_FLIGHT];
    VkBool32 depth_ready[MAX_FRAMES_IN_FLIGHT];

    // Offscreen output or a byte-preserving staging image for presentation.
    OffscreenTarget still[MAX_FRAMES_IN_FLIGHT];
    VkExtent2D still_extent;
    uint32_t last_still_slot;

    VkDescriptorSetLayout desc_layout;
    VkDescriptorPool desc_pool;
    VkPipelineLayout pipe_layout;
    VkPipeline pipe_opaque;
    VkPipeline pipe_alpha;
    VkPipeline pipe_alpha_ui;
    VkPipeline pipe_alpha_paint;

    // Multi-pass BackdropBlur + KIND_LAYER post-processing resources
    VkSampler post_sampler;
    VkDescriptorSetLayout post_dsl;
    VkDescriptorPool post_dp;
    VkPipelineLayout post_pl;
    VkPipeline pipe_post_copy;
    VkPipeline pipe_post_blend;
    VkPipeline pipe_post_restore;
    Backdrop *panels;
    OffscreenTarget *crops;
    uint64_t panel_count;
    uint32_t layer_count;
    OffscreenTarget layer_pool[MAX_LAYER_DEPTH];
    uint32_t post_width;
    uint32_t post_height;
    VkFormat post_format;

    VkCommandPool cmd_pool;
    FrameSlot slots[MAX_FRAMES_IN_FLIGHT];
    uint32_t frame_slot;
    AppendBuffer outlines;
    AppendBuffer images;

    // Function tables
    PFN_vkDestroyDevice pfn_destroy_device;
    PFN_vkDeviceWaitIdle pfn_wait_idle;
    PFN_vkCreateSwapchainKHR pfn_create_swapchain;
    PFN_vkDestroySwapchainKHR pfn_destroy_swapchain;
    PFN_vkGetSwapchainImagesKHR pfn_get_swap_images;
    PFN_vkAcquireNextImageKHR pfn_acquire_next;
    PFN_vkQueuePresentKHR pfn_present;
    PFN_vkCreateImage pfn_create_image;
    PFN_vkDestroyImage pfn_destroy_image;
    PFN_vkGetImageMemoryRequirements pfn_img_mem_req;
    PFN_vkBindImageMemory pfn_bind_img_mem;
    PFN_vkCreateImageView pfn_create_view;
    PFN_vkDestroyImageView pfn_destroy_view;
    PFN_vkCreateBuffer pfn_create_buffer;
    PFN_vkDestroyBuffer pfn_destroy_buffer;
    PFN_vkGetBufferMemoryRequirements pfn_buf_mem_req;
    PFN_vkBindBufferMemory pfn_bind_buf_mem;
    PFN_vkAllocateMemory pfn_alloc_mem;
    PFN_vkFreeMemory pfn_free_mem;
    PFN_vkMapMemory pfn_map_mem;
    PFN_vkUnmapMemory pfn_unmap_mem;
    PFN_vkCreateShaderModule pfn_create_shader;
    PFN_vkDestroyShaderModule pfn_destroy_shader;
    PFN_vkCreateDescriptorSetLayout pfn_create_dsl;
    PFN_vkDestroyDescriptorSetLayout pfn_destroy_dsl;
    PFN_vkCreateDescriptorPool pfn_create_dp;
    PFN_vkDestroyDescriptorPool pfn_destroy_dp;
    PFN_vkAllocateDescriptorSets pfn_alloc_ds;
    PFN_vkUpdateDescriptorSets pfn_update_ds;
    PFN_vkCreatePipelineLayout pfn_create_pl;
    PFN_vkDestroyPipelineLayout pfn_destroy_pl;
    PFN_vkCreateGraphicsPipelines pfn_create_pipes;
    PFN_vkDestroyPipeline pfn_destroy_pipe;
    PFN_vkCreateCommandPool pfn_create_cp;
    PFN_vkDestroyCommandPool pfn_destroy_cp;
    PFN_vkAllocateCommandBuffers pfn_alloc_cb;
    PFN_vkBeginCommandBuffer pfn_begin_cb;
    PFN_vkEndCommandBuffer pfn_end_cb;
    PFN_vkCreateSemaphore pfn_create_sem;
    PFN_vkDestroySemaphore pfn_destroy_sem;
    PFN_vkCreateFence pfn_create_fence;
    PFN_vkDestroyFence pfn_destroy_fence;
    PFN_vkWaitForFences pfn_wait_fences;
    PFN_vkResetFences pfn_reset_fences;
    PFN_vkGetFenceStatus pfn_fence_status;
    PFN_vkCreateQueryPool pfn_create_queries;
    PFN_vkDestroyQueryPool pfn_destroy_queries;
    PFN_vkGetQueryPoolResults pfn_query_results;
    PFN_vkCmdResetQueryPool pfn_cmd_reset_queries;
    PFN_vkCmdWriteTimestamp pfn_cmd_stamp;
    PFN_vkGetCalibratedTimestampsEXT pfn_calibrate;
    PFN_vkQueueSubmit pfn_queue_submit;
    PFN_vkCmdPipelineBarrier pfn_cmd_barrier;
    PFN_vkCreateRenderPass pfn_create_pass;
    PFN_vkDestroyRenderPass pfn_destroy_pass;
    PFN_vkCreateFramebuffer pfn_create_frame;
    PFN_vkDestroyFramebuffer pfn_destroy_frame;
    PFN_vkCmdBeginRenderPass pfn_cmd_begin_pass;
    PFN_vkCmdEndRenderPass pfn_cmd_end_pass;
    PFN_vkCmdBindPipeline pfn_cmd_bind_pipe;
    PFN_vkCmdBindDescriptorSets pfn_cmd_bind_ds;
    PFN_vkCmdPushConstants pfn_cmd_push;
    PFN_vkCmdSetViewport pfn_cmd_viewport;
    PFN_vkCmdSetScissor pfn_cmd_scissor;
    PFN_vkCreateSampler pfn_create_sampler;
    PFN_vkDestroySampler pfn_destroy_sampler;
    PFN_vkCmdDraw pfn_cmd_draw;
    PFN_vkCmdCopyImage pfn_cmd_copy_image;
    PFN_vkCmdCopyImageToBuffer pfn_cmd_copy_img_to_buf;
};

static int32_t find_memory_type(const HuiVulkan *st, uint32_t type_bits, VkFlags props) {
    for (uint32_t i = 0; i < st->mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1u << i)) && ((st->mem_props.memoryTypes[i].propertyFlags & props) == props)) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void destroy_mapped_buffer(HuiVulkan *st, MappedBuffer *mb) {
    if (mb->mapped) st->pfn_unmap_mem(st->device, mb->memory);
    if (mb->buffer) st->pfn_destroy_buffer(st->device, mb->buffer, NULL);
    if (mb->memory) st->pfn_free_mem(st->device, mb->memory, NULL);
    memset(mb, 0, sizeof(*mb));
}

// Replaces `mb` with one of at least `need` bytes. No submission may still read the old one.
static VkResult grow_mapped_buffer(HuiVulkan *st, MappedBuffer *mb, VkDeviceSize need) {
    VkDeviceSize cap = mb->capacity * 2u;
    if (cap < 262144u) cap = 262144u;
    if (cap < need) cap = need;
    destroy_mapped_buffer(st, mb);

    VkBufferCreateInfo bci = {0};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = cap;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VkResult r = st->pfn_create_buffer(st->device, &bci, NULL, &mb->buffer);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_buf_mem_req(st->device, mb->buffer, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo mai = {0};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = (uint32_t)mt;
    r = mt < 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : st->pfn_alloc_mem(st->device, &mai, NULL, &mb->memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_buf_mem(st->device, mb->buffer, mb->memory, 0);
    if (r == VK_SUCCESS) r = st->pfn_map_mem(st->device, mb->memory, 0, cap, 0, &mb->mapped);
    if (r != VK_SUCCESS) {
        destroy_mapped_buffer(st, mb);
        return r;
    }
    mb->capacity = cap;
    return VK_SUCCESS;
}

static void bind_buffer(HuiVulkan *st, FrameSlot *slot, uint32_t binding, const MappedBuffer *mb) {
    VkDescriptorBufferInfo info = { mb->buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = {0};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = slot->desc_set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &info;
    st->pfn_update_ds(st->device, 1, &write, 0, NULL);
}

// Brings the slot's own copy of the instance stream up to date, writing only the instances that
// differ from what it holds. The slot's last submission must have retired.
static VkResult write_instances(HuiVulkan *st, FrameSlot *slot, const uint32_t *words, uint64_t len) {
    VkDeviceSize bytes = (VkDeviceSize)len * sizeof(uint32_t);
    if (bytes > slot->instances.capacity) {
        slot->held = 0;
        VkResult r = grow_mapped_buffer(st, &slot->instances, bytes);
        if (r != VK_SUCCESS) return r;
        uint32_t *shadow = (uint32_t *)realloc(slot->shadow, (size_t)slot->instances.capacity);
        if (!shadow) return VK_ERROR_OUT_OF_HOST_MEMORY;
        slot->shadow = shadow;
        bind_buffer(st, slot, 0, &slot->instances);
    }
    // D16 cannot resolve the shader's 1/262144 depth steps. Draw in painter's
    // order on that format. Strip the opaque hint only from changed GPU records.
    // The shadow always holds the caller's original, including every clip bit.
    uint32_t *target = slot->instances.mapped;
    if (st->depth_format == VK_FORMAT_D16_UNORM) {
        for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) {
            if (at < slot->held && !memcmp(words + at, slot->shadow + at, INSTANCE_BYTES)) continue;
            memcpy(slot->shadow + at, words + at, INSTANCE_BYTES);
            memcpy(target + at, words + at, INSTANCE_BYTES);
            if (words[at + 30u] & FLAG_OPAQUE) target[at + 30u] = words[at + 30u] & ~FLAG_OPAQUE;
            st->uploaded_bytes += INSTANCE_BYTES;
        }
    } else {
        st->uploaded_bytes += write_changed_instances(target, slot->shadow, slot->held, words, len);
    }
    if (len > slot->held) slot->held = len;
    return VK_SUCCESS;
}

// Frames in flight keep reading the words they know while new ones are written behind them. Only
// for words that are written over, from `edited[i]` to `edited[i + 1]`, do those frames end first.
static VkResult send_words(
    HuiVulkan *st, AppendBuffer *ab, uint32_t binding, const uint32_t *words, uint64_t len,
    const uint64_t *edited, uint64_t edited_len
) {
    VkDeviceSize bytes = (VkDeviceSize)len * sizeof(uint32_t);
    VkBool32 anew = len < ab->held || bytes > ab->buf.capacity;
    if (anew || (edited_len > 0u && ab->held > 0u)) {
        VkResult r = st->pfn_wait_idle(st->device);
        if (r != VK_SUCCESS) return r;
        if (anew) ab->held = 0;
        if (bytes > ab->buf.capacity) {
            r = grow_mapped_buffer(st, &ab->buf, bytes);
            if (r != VK_SUCCESS) return r;
            for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
                bind_buffer(st, &st->slots[i], binding, &ab->buf);
            }
        }
    }
    for (uint64_t i = 0; i + 1u < edited_len; i += 2u) {
        uint64_t end = edited[i + 1u] < ab->held ? edited[i + 1u] : ab->held;
        if (edited[i] >= end) continue;
        size_t again = (size_t)(end - edited[i]) * sizeof(uint32_t);
        memcpy((uint32_t *)ab->buf.mapped + edited[i], words + edited[i], again);
        st->uploaded_bytes += again;
    }
    size_t run = (size_t)(len - ab->held) * sizeof(uint32_t);
    if (run > 0) memcpy((uint32_t *)ab->buf.mapped + ab->held, words + ab->held, run);
    st->uploaded_bytes += run;
    ab->held = len;
    return VK_SUCCESS;
}

// Clear and load passes are compatible. Both reset depth because an
// interrupted scene resumes in painter's order above its earlier batches.
// The horizontal blur is a color-only pass.
static VkResult create_pass(HuiVulkan *st, VkAttachmentLoadOp load, VkBool32 depth, VkRenderPass *out) {
    VkAttachmentDescription attachments[2] = {
        { .format = st->swap_format, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = load, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL },
        { .format = st->depth_format, .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
          .finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL },
    };
    VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference depth_ref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &color_ref,
        .pDepthStencilAttachment = depth ? &depth_ref : NULL,
    };
    // A resumed pass loads earlier color writes and reuses the slot's depth.
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkAccessFlags writes = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkSubpassDependency dependency = {
        .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
        .srcStageMask = stages, .dstStageMask = stages, .srcAccessMask = writes,
        .dstAccessMask = writes | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT,
        .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
    };
    VkRenderPassCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = depth ? 2u : 1u, .pAttachments = attachments,
        .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 1, .pDependencies = &dependency,
    };
    return st->pfn_create_pass(st->device, &info, NULL, out);
}

static VkResult create_framebuffer(HuiVulkan *st, VkImageView color, VkImageView depth,
                                   VkExtent2D extent, VkFramebuffer *out) {
    VkImageView views[2] = { color, depth };
    VkFramebufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = depth ? st->clear_pass : st->copy_pass,
        .attachmentCount = depth ? 2u : 1u, .pAttachments = views,
        .width = extent.width, .height = extent.height, .layers = 1,
    };
    return st->pfn_create_frame(st->device, &info, NULL, out);
}

static void destroy_frames(HuiVulkan *st, VkFramebuffer frames[MAX_FRAMES_IN_FLIGHT]) {
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) {
        if (frames[i]) st->pfn_destroy_frame(st->device, frames[i], NULL);
        frames[i] = VK_NULL_HANDLE;
    }
}

static void destroy_offscreen_target(HuiVulkan *st, OffscreenTarget *t) {
    if (!st->device) return;
    destroy_frames(st, t->frames);
    if (t->view) { st->pfn_destroy_view(st->device, t->view, NULL); t->view = 0; }
    if (t->image) { st->pfn_destroy_image(st->device, t->image, NULL); t->image = 0; }
    if (t->memory) { st->pfn_free_mem(st->device, t->memory, NULL); t->memory = 0; }
    t->desc_set = 0;
}

static void destroy_post_targets(HuiVulkan *st) {
    for (uint64_t i = 0; i < st->panel_count * 2; ++i) destroy_offscreen_target(st, st->crops + i);
    free_backdrops(st->panels, st->panel_count);
    free(st->crops);
    st->crops = NULL;
    st->panels = NULL;
    st->panel_count = st->layer_count = 0;
    for (uint32_t i = 0; i < MAX_LAYER_DEPTH; i++) {
        destroy_offscreen_target(st, &st->layer_pool[i]);
    }
    if (st->post_dp) {
        st->pfn_destroy_dp(st->device, st->post_dp, NULL);
        st->post_dp = 0;
    }
    st->post_width = 0;
    st->post_height = 0;
    st->post_format = 0;
}

// An image that can be drawn into and copied from. The caller destroys what a failure left behind.
static VkResult create_color_target(HuiVulkan *st, OffscreenTarget *t, uint32_t w, uint32_t h, VkFormat fmt) {
    t->extent = (VkExtent2D){w, h};
    VkImageCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = fmt;
    ici.extent.width = w;
    ici.extent.height = h;
    ici.extent.depth = 1u;
    ici.mipLevels = 1u;
    ici.arrayLayers = 1u;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
              | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = st->pfn_create_image(st->device, &ici, NULL, &t->image);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_img_mem_req(st->device, t->image, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt < 0) mt = find_memory_type(st, req.memoryTypeBits, 0);
    if (mt < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mt };
    r = st->pfn_alloc_mem(st->device, &mai, NULL, &t->memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_img_mem(st->device, t->image, t->memory, 0);
    if (r != VK_SUCCESS) return r;

    VkImageViewCreateInfo ivci = {0};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = t->image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = fmt;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1u;
    ivci.subresourceRange.layerCount = 1u;
    return st->pfn_create_view(st->device, &ivci, NULL, &t->view);
}

// Post targets and framebuffers borrow the depth views, even when the new
// surface has the same size as the old one.
static void destroy_targets(HuiVulkan *st) {
    destroy_post_targets(st);
    for (uint32_t i = 0; i < MAX_SWAPCHAIN_IMAGES; i++) destroy_frames(st, st->swap_frames[i]);
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        destroy_offscreen_target(st, &st->still[i]);
        if (st->depth_view[i]) st->pfn_destroy_view(st->device, st->depth_view[i], NULL);
        if (st->depth_image[i]) st->pfn_destroy_image(st->device, st->depth_image[i], NULL);
        if (st->depth_mem[i]) st->pfn_free_mem(st->device, st->depth_mem[i], NULL);
        st->depth_view[i] = 0;
        st->depth_image[i] = 0;
        st->depth_mem[i] = 0;
        st->depth_ready[i] = VK_FALSE;
    }
    for (uint32_t i = 0; i < MAX_SWAPCHAIN_IMAGES; i++) {
        if (st->swap_views[i]) st->pfn_destroy_view(st->device, st->swap_views[i], NULL);
        if (st->render_done[i]) st->pfn_destroy_sem(st->device, st->render_done[i], NULL);
        st->swap_views[i] = 0;
        st->render_done[i] = 0;
    }
    if (st->swapchain) st->pfn_destroy_swapchain(st->device, st->swapchain, NULL);
    st->swapchain = 0;
    st->still_extent = (VkExtent2D){0};
    st->last_still_slot = 0;
}

static VkImageAspectFlags depth_aspects(VkFormat format) {
    if (format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT)
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    return VK_IMAGE_ASPECT_DEPTH_BIT;
}

static VkResult create_depth_target(
    HuiVulkan *st, VkExtent2D ext, VkImage *image, VkDeviceMemory *memory, VkImageView *target)
{
    VkImageCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = st->depth_format;
    ici.extent.width = ext.width;
    ici.extent.height = ext.height;
    ici.extent.depth = 1;
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkResult r = st->pfn_create_image(st->device, &ici, NULL, image);
    if (r != VK_SUCCESS) return r;

    VkMemoryRequirements req = {0};
    st->pfn_img_mem_req(st->device, *image, &req);
    int32_t mt = find_memory_type(st, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt < 0) mt = find_memory_type(st, req.memoryTypeBits, 0);
    if (mt < 0) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, (uint32_t)mt };
    r = st->pfn_alloc_mem(st->device, &mai, NULL, memory);
    if (r == VK_SUCCESS) r = st->pfn_bind_img_mem(st->device, *image, *memory, 0);
    if (r != VK_SUCCESS) return r;

    VkImageViewCreateInfo ivci = {0};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = *image;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = st->depth_format;
    ivci.subresourceRange.aspectMask = depth_aspects(st->depth_format);
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    return st->pfn_create_view(st->device, &ivci, NULL, target);
}

static VkBool32 supports_format(HuiVulkan *st, VkFormat format, VkFormatFeatureFlags needed) {
    VkFormatProperties props;
    st->pfn_format_props(st->phys, format, &props);
    return (props.optimalTilingFeatures & needed) == needed;
}

static VkFormat pick_depth(HuiVulkan *st) {
    static const VkFormat formats[] = {
        VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM,
    };
    for (size_t i = 0; i < sizeof(formats) / sizeof(*formats); ++i) {
        if (supports_format(st, formats[i], VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) return formats[i];
    }
    return VK_FORMAT_UNDEFINED;
}

// The shader supplies display-space colors. Never let a hardware sRGB
// conversion change either stored bytes or the space in which they blend.
static VkResult pick_format(HuiVulkan *st) {
    VkSurfaceFormatKHR fmts[64];
    uint32_t count = 64u;
    if (st->surface) {
        VkResult r = st->pfn_surf_fmts(st->phys, st->surface, &count, fmts);
        if (r < 0) return r;
    }
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    const VkFormat unorm[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    const VkFormat srgb[] = { VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB };
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t i = 0; i < 2; ++i) {
            uint32_t channel = st->surface ? i : 1u - i;
            VkFormat draw = unorm[channel], present = pass ? srgb[channel] : draw;
            if (!supports_format(st, draw, needed)) continue;
            if (st->surface) {
                uint32_t j;
                for (j = 0; j < count; ++j) {
                    if (fmts[j].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
                    if (fmts[j].format == present || (count == 1 && fmts[j].format == VK_FORMAT_UNDEFINED)) break;
                }
                if (j == count) continue;
            }
            st->swap_format = draw;
            st->surface_format = present;
            st->swap_color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            return VK_SUCCESS;
        }
    }
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

// Both the offscreen path and a surface requiring a raw copy have one
// staging image per slot. Direct presentation binds each acquired image to
// either slot's depth attachment without allocating during submission.
static VkResult create_targets(HuiVulkan *st, VkExtent2D extent, uint32_t direct_images) {
    for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT; ++slot) {
        VkResult r = create_depth_target(st, extent, &st->depth_image[slot],
            &st->depth_mem[slot], &st->depth_view[slot]);
        if (r != VK_SUCCESS) return r;
        if (direct_images) {
            for (uint32_t i = 0; i < direct_images; ++i) {
                r = create_framebuffer(st, st->swap_views[i], st->depth_view[slot], extent, &st->swap_frames[i][slot]);
                if (r != VK_SUCCESS) return r;
            }
        } else {
            OffscreenTarget *t = &st->still[slot];
            r = create_color_target(st, t, extent.width, extent.height, st->swap_format);
            if (r != VK_SUCCESS) return r;
            r = create_framebuffer(st, t->view, st->depth_view[slot], extent, &t->frames[slot]);
            if (r != VK_SUCCESS) return r;
        }
    }
    return VK_SUCCESS;
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo) v = lo;
    if (hi > 0u && v > hi) v = hi;
    return v;
}

static VkCompositeAlphaFlagBitsKHR choose_composite_alpha(VkFlags supported) {
    static const VkCompositeAlphaFlagBitsKHR order[4] = {
        VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR,
        VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
    };
    for (uint32_t i = 0; i < 4u; i++) {
        if (supported & order[i]) return order[i];
    }
    return 0u;
}

// Replaces the swapchain. No submission may still use the old one.
static VkResult create_swapchain_resources(HuiVulkan *st) {
    destroy_targets(st);

    VkSurfaceCapabilitiesKHR caps = {0};
    VkResult r = st->pfn_surf_caps(st->phys, st->surface, &caps);
    if (r != VK_SUCCESS) return r;

    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    VkPresentModeKHR modes[16];
    uint32_t mode_count = 16u;
    if (st->platform.prefer_mailbox && st->pfn_surf_modes(st->phys, st->surface, &mode_count, modes) >= 0) {
        for (uint32_t i = 0; i < mode_count; i++) {
            if (modes[i] == VK_PRESENT_MODE_MAILBOX_KHR) present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
        }
    }

    VkExtent2D ext = { st->width, st->height };
    if (caps.currentExtent.width != 0xFFFFFFFFu && caps.currentExtent.height != 0xFFFFFFFFu) {
        ext = caps.currentExtent;
    }
    if (caps.maxImageExtent.width == 0u || caps.maxImageExtent.height == 0u) {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    ext.width = clamp_u32(ext.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    ext.height = clamp_u32(ext.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    if (ext.width == 0u || ext.height == 0u) {
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    VkCompositeAlphaFlagBitsKHR composite_alpha = choose_composite_alpha(caps.supportedCompositeAlpha);
    if (composite_alpha == 0u) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    st->swap_extent = ext;
    st->present_mode = present_mode;

    uint32_t img_count = caps.minImageCount + 1u;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;

    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = st->surface;
    sci.minImageCount = img_count;
    sci.imageFormat = st->surface_format;
    sci.imageColorSpace = st->swap_color_space;
    sci.imageExtent = ext;
    sci.imageArrayLayers = 1;
    // Backdrops must be able to read the scene. When a surface cannot be
    // read, or exposes only sRGB, draw to UNORM and copy the bytes unmodified.
    const VkImageUsageFlags direct = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    st->copy_present = st->surface_format != st->swap_format || (caps.supportedUsageFlags & direct) != direct;
    sci.imageUsage = st->copy_present ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : direct;
    if ((caps.supportedUsageFlags & sci.imageUsage) != sci.imageUsage) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
        ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : caps.currentTransform;
    sci.compositeAlpha = composite_alpha;
    sci.presentMode = present_mode;
    sci.clipped = VK_TRUE;
    r = st->pfn_create_swapchain(st->device, &sci, NULL, &st->swapchain);
    if (r != VK_SUCCESS) {
        st->swapchain = 0;
        return r;
    }

    // An acquired index past the arrays would be out of bounds, so VK_INCOMPLETE is a failure.
    uint32_t actual = MAX_SWAPCHAIN_IMAGES;
    r = st->pfn_get_swap_images(st->device, st->swapchain, &actual, st->swap_images);
    if (r > 0) r = VK_ERROR_INITIALIZATION_FAILED;
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    for (uint32_t i = 0; r == VK_SUCCESS && i < actual; i++) {
        r = st->pfn_create_sem(st->device, &smci, NULL, &st->render_done[i]);
        if (r != VK_SUCCESS || st->copy_present) continue;
        VkImageViewCreateInfo ivci = {0};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = st->swap_images[i];
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = st->swap_format;
        ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ivci.subresourceRange.levelCount = 1;
        ivci.subresourceRange.layerCount = 1;
        r = st->pfn_create_view(st->device, &ivci, NULL, &st->swap_views[i]);
    }
    if (r == VK_SUCCESS) r = create_targets(st, ext, st->copy_present ? 0u : actual);
    if (r != VK_SUCCESS) {
        destroy_targets(st);
        return r;
    }
    st->swap_stale = VK_FALSE;
    return VK_SUCCESS;
}

typedef struct {
    VkShaderModule vert, frag, opaque_vs, opaque_fs, ui_fs, paint_fs, post_vs, post_fs;
} ShaderModules;

static VkResult create_graphics_pipelines(HuiVulkan *st, const ShaderModules *modules) {
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = modules->vert;
    stages[0].pName = "vs_ui";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = modules->frag;
    stages[1].pName = "fs_vk";

    VkPipelineVertexInputStateCreateInfo vi = {0};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

    VkPipelineInputAssemblyStateCreateInfo ia = {0};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;

    VkPipelineViewportStateCreateInfo vp = {0};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = {0};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2;
    dyn.pDynamicStates = dyn_states;

    // 1. Opaque early-Z pre-pass pipeline.
    VkPipelineDepthStencilStateCreateInfo ds_opaque = {0};
    ds_opaque.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds_opaque.depthTestEnable = VK_TRUE;
    ds_opaque.depthWriteEnable = VK_TRUE;
    ds_opaque.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba_opaque = {0};
    cba_opaque.blendEnable = VK_FALSE;
    cba_opaque.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_opaque = {0};
    cb_opaque.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_opaque.attachmentCount = 1;
    cb_opaque.pAttachments = &cba_opaque;

    VkGraphicsPipelineCreateInfo gp_opaque = {0};
    gp_opaque.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_opaque.renderPass = st->clear_pass;
    gp_opaque.stageCount = 2;
    gp_opaque.pStages = stages;
    gp_opaque.pVertexInputState = &vi;
    gp_opaque.pInputAssemblyState = &ia;
    gp_opaque.pViewportState = &vp;
    gp_opaque.pRasterizationState = &rs;
    gp_opaque.pMultisampleState = &ms;
    gp_opaque.pDepthStencilState = &ds_opaque;
    gp_opaque.pColorBlendState = &cb_opaque;
    gp_opaque.pDynamicState = &dyn;
    gp_opaque.layout = st->pipe_layout;

    // 2. Premultiplied alpha pass pipeline (reads early-Z depth buffer).
    VkPipelineDepthStencilStateCreateInfo ds_alpha = {0};
    ds_alpha.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    ds_alpha.depthTestEnable = VK_TRUE;
    ds_alpha.depthWriteEnable = VK_FALSE;
    ds_alpha.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState cba_alpha = {0};
    cba_alpha.blendEnable = VK_TRUE;
    cba_alpha.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_alpha.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_alpha.colorBlendOp = VK_BLEND_OP_ADD;
    cba_alpha.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_alpha.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_alpha.alphaBlendOp = VK_BLEND_OP_ADD;
    cba_alpha.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_alpha = {0};
    cb_alpha.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_alpha.attachmentCount = 1;
    cb_alpha.pAttachments = &cba_alpha;

    VkGraphicsPipelineCreateInfo gp_alpha = gp_opaque;
    gp_alpha.pDepthStencilState = &ds_alpha;
    gp_alpha.pColorBlendState = &cb_alpha;

    VkPipelineShaderStageCreateInfo solid[2] = { stages[0], stages[1] };
    solid[0].module = modules->opaque_vs;
    solid[0].pName = "vs_op";
    solid[1].module = modules->opaque_fs;
    solid[1].pName = "fs_op";
    gp_opaque.pStages = solid;

    VkPipelineShaderStageCreateInfo ui[2] = { stages[0], stages[1] };
    ui[1].module = modules->ui_fs;
    ui[1].pName = "fs_ui";
    VkGraphicsPipelineCreateInfo gp_alpha_ui = gp_alpha;
    gp_alpha_ui.pStages = ui;
    VkPipelineShaderStageCreateInfo paint[2] = { stages[0], stages[1] };
    paint[1].module = modules->paint_fs;
    paint[1].pName = "fs_paint";
    VkGraphicsPipelineCreateInfo gp_alpha_paint = gp_alpha;
    gp_alpha_paint.pStages = paint;
    VkGraphicsPipelineCreateInfo infos[4] = { gp_opaque, gp_alpha, gp_alpha_ui, gp_alpha_paint };
    VkPipeline out_pipes[4] = { 0 };
    VkResult r = st->pfn_create_pipes(st->device, 0, 4, infos, NULL, out_pipes);
    // A failed batch still transfers every non-null pipeline to destroy_pipelines.
    st->pipe_opaque = out_pipes[0];
    st->pipe_alpha = out_pipes[1];
    st->pipe_alpha_ui = out_pipes[2];
    st->pipe_alpha_paint = out_pipes[3];
    return r;
}

static VkResult create_post_target(HuiVulkan *st, OffscreenTarget *t, uint32_t w, uint32_t h, VkBool32 depth) {
    VkResult r = create_color_target(st, t, w, h, st->swap_format);
    if (r != VK_SUCCESS) return r;
    for (uint32_t slot = 0; slot < (depth ? MAX_FRAMES_IN_FLIGHT : 1u); ++slot) {
        r = create_framebuffer(st, t->view, depth ? st->depth_view[slot] : VK_NULL_HANDLE, t->extent, &t->frames[slot]);
        if (r != VK_SUCCESS) return r;
    }

    VkDescriptorSetAllocateInfo dsai = {0};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = st->post_dp;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts = &st->post_dsl;
    r = st->pfn_alloc_ds(st->device, &dsai, &t->desc_set);
    if (r != VK_SUCCESS) return r;

    VkDescriptorImageInfo img_info = { 0, t->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo samp_info = { st->post_sampler, 0, VK_IMAGE_LAYOUT_UNDEFINED };
    VkWriteDescriptorSet writes[2];
    memset(writes, 0, sizeof(writes));
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = t->desc_set;
    writes[0].dstBinding = 0u;
    writes[0].descriptorCount = 1u;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo = &img_info;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = t->desc_set;
    writes[1].dstBinding = 1u;
    writes[1].descriptorCount = 1u;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    writes[1].pImageInfo = &samp_info;
    st->pfn_update_ds(st->device, 2u, writes, 0u, NULL);
    return VK_SUCCESS;
}

static VkResult ensure_post_targets(HuiVulkan *st, uint32_t w, uint32_t h,
    const uint32_t *words, uint32_t count, float scale) {
    if (!st->device || !st->post_dsl || !st->post_sampler) return VK_ERROR_OUT_OF_HOST_MEMORY;
    uint64_t n;
    uint32_t layers = post_counts(words, count, &n);
    if (n > (UINT32_MAX - layers) / 2) return VK_ERROR_OUT_OF_HOST_MEMORY;
    int same = st->post_width == w && st->post_height == h && st->post_format == st->swap_format
        && st->panel_count == n && st->layer_count == layers;
    for (uint64_t i = 0, j = 0; same && i < count; ++i) {
        const uint32_t *record = words + i * 32;
        if (record[17] != KIND_BACKDROP_BLUR) continue;
        BlurBox a = st->panels[j].box, b = blur_box(record, scale, w, h);
        if (a.sw != b.sw || a.sh != b.sh || a.w != b.w) same = 0;
        st->panels[j++].box = b;
    }
    if (same) return VK_SUCCESS;
    VkResult r = st->pfn_wait_idle(st->device);
    if (r != VK_SUCCESS) return r;
    destroy_post_targets(st);
    if (n) {
        st->panels = calloc(n, sizeof(*st->panels));
        st->crops = calloc(n * 2, sizeof(*st->crops));
        if (!st->panels || !st->crops) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    st->panel_count = n;
    st->layer_count = layers;
    uint32_t total_sets = (uint32_t)(n * 2) + layers;
    if (!total_sets) return VK_SUCCESS;
    VkDescriptorPoolSize sizes[2] = {
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, total_sets },
        { VK_DESCRIPTOR_TYPE_SAMPLER, total_sets },
    };
    VkDescriptorPoolCreateInfo dpci = {0};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = total_sets;
    dpci.poolSizeCount = 2u;
    dpci.pPoolSizes = sizes;
    r = st->pfn_create_dp(st->device, &dpci, NULL, &st->post_dp);
    if (r != VK_SUCCESS) return r;

    for (uint64_t i = 0, j = 0; i < count; ++i) {
        const uint32_t *record = words + i * 32;
        if (record[17] != KIND_BACKDROP_BLUR) continue;
        BlurBox box = blur_box(record, scale, w, h);
        st->panels[j].box = box;
        OffscreenTarget *pair = st->crops + 2 * j++;
        if (!box.w) continue;
        r = create_post_target(st, pair, box.sw, box.sh, VK_TRUE);
        if (r == VK_SUCCESS) r = create_post_target(st, pair + 1, box.w, box.sh, VK_FALSE);
        if (r != VK_SUCCESS) return r;
    }
    for (uint32_t i = 0; i < layers; i++) {
        r = create_post_target(st, &st->layer_pool[i], w, h, VK_TRUE);
        if (r != VK_SUCCESS) return r;
    }
    st->post_width = w;
    st->post_height = h;
    st->post_format = st->swap_format;
    return VK_SUCCESS;
}

static VkResult create_post_layout(HuiVulkan *st) {
    VkSamplerCreateInfo sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = VK_FILTER_NEAREST;
    sci.minFilter = VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkResult r = st->pfn_create_sampler(st->device, &sci, NULL, &st->post_sampler);
    if (r != VK_SUCCESS) return r;

    VkDescriptorSetLayoutBinding bindings[2];
    memset(bindings, 0, sizeof(bindings));
    bindings[0].binding = 0u;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    bindings[0].descriptorCount = 1u;
    bindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding = 1u;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    bindings[1].descriptorCount = 1u;
    bindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 2u;
    dslci.pBindings = bindings;
    r = st->pfn_create_dsl(st->device, &dslci, NULL, &st->post_dsl);
    if (r != VK_SUCCESS) return r;

    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(PostParams) };
    VkPipelineLayoutCreateInfo plci = {0};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts = &st->post_dsl;
    plci.pushConstantRangeCount = 1u;
    plci.pPushConstantRanges = &pcr;
    r = st->pfn_create_pl(st->device, &plci, NULL, &st->post_pl);
    if (r != VK_SUCCESS) return r;
    return VK_SUCCESS;
}

static VkResult create_post_pipelines(HuiVulkan *st, const ShaderModules *modules) {
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = modules->post_vs;
    stages[0].pName = "vs_vk";
    stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = modules->post_fs;
    stages[1].pName = "fs_vk";

    VkPipelineVertexInputStateCreateInfo vi = {0};
    vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo ia = {0};
    ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = {0};
    vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    vp.viewportCount = 1u;
    vp.scissorCount = 1u;
    VkPipelineRasterizationStateCreateInfo rs = {0};
    rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds_off = {0};
    ds_off.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    VkDynamicState dyn_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn = {0};
    dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dyn.dynamicStateCount = 2u;
    dyn.pDynamicStates = dyn_states;

    VkPipelineColorBlendAttachmentState cba_copy = {0};
    cba_copy.blendEnable = VK_FALSE;
    cba_copy.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_copy = {0};
    cb_copy.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_copy.attachmentCount = 1u;
    cb_copy.pAttachments = &cba_copy;

    VkPipelineColorBlendAttachmentState cba_blend = {0};
    cba_blend.blendEnable = VK_TRUE;
    cba_blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_blend.colorBlendOp = VK_BLEND_OP_ADD;
    cba_blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba_blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba_blend.alphaBlendOp = VK_BLEND_OP_ADD;
    cba_blend.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo cb_blend = {0};
    cb_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_blend.attachmentCount = 1u;
    cb_blend.pAttachments = &cba_blend;

    VkGraphicsPipelineCreateInfo gp_copy = {0};
    gp_copy.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_copy.renderPass = st->copy_pass;
    gp_copy.stageCount = 2u;
    gp_copy.pStages = stages;
    gp_copy.pVertexInputState = &vi;
    gp_copy.pInputAssemblyState = &ia;
    gp_copy.pViewportState = &vp;
    gp_copy.pRasterizationState = &rs;
    gp_copy.pMultisampleState = &ms;
    gp_copy.pDepthStencilState = &ds_off;
    gp_copy.pColorBlendState = &cb_copy;
    gp_copy.pDynamicState = &dyn;
    gp_copy.layout = st->post_pl;

    VkGraphicsPipelineCreateInfo gp_blend = gp_copy;
    gp_blend.renderPass = st->load_pass;
    gp_blend.pColorBlendState = &cb_blend;

    VkGraphicsPipelineCreateInfo gp_restore = gp_blend;
    gp_restore.pColorBlendState = &cb_copy;
    VkGraphicsPipelineCreateInfo infos[3] = { gp_copy, gp_blend, gp_restore };
    VkPipeline out_pipes[3] = {0};
    VkResult r = st->pfn_create_pipes(st->device, 0, 3u, infos, NULL, out_pipes);
    st->pipe_post_copy = out_pipes[0];
    st->pipe_post_blend = out_pipes[1];
    st->pipe_post_restore = out_pipes[2];
    return r;
}

static void barrier_image(
    HuiVulkan *st,
    VkCommandBuffer cmd,
    VkImage img,
    uint32_t aspect,
    VkImageLayout old_layout,
    VkImageLayout new_layout,
    VkPipelineStageFlags src_stage,
    VkAccessFlags src_access,
    VkPipelineStageFlags dst_stage,
    VkAccessFlags dst_access)
{
    VkImageMemoryBarrier b = {0};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src_access;
    b.dstAccessMask = dst_access;
    b.oldLayout = old_layout;
    b.newLayout = new_layout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange.aspectMask = aspect;
    b.subresourceRange.levelCount = 1u;
    b.subresourceRange.layerCount = 1u;
    st->pfn_cmd_barrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

static float bits_to_f32(uint32_t bits) {
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

#define FAST_ALPHA_KIND_MASK ((1u << 0u) | (1u << 2u) | (1u << 5u) | (1u << 15u))

static VkPipeline alpha_for(HuiVulkan *st, VkPipeline alpha, uint32_t kind) {
    if (kind == KIND_CARD_FIELD) return st->pipe_alpha;
    if (alpha != st->pipe_alpha_ui || (kind < 16u && ((1u << kind) & FAST_ALPHA_KIND_MASK))) return alpha;
    if (st->vert_spv.words != k_uber_vert_spv || st->frag_spv.words != k_uber_frag_spv) return st->pipe_alpha;
    return st->pipe_alpha_paint;
}

// `flags` holds the flags of every record of the batch.
static void flush_uber_batch(
    HuiVulkan *st,
    VkCommandBuffer cmd,
    VkDescriptorSet desc_set,
    uint32_t batch_start,
    uint32_t batch_count,
    uint32_t flags,
    VkPipeline alpha,
    float viewport_w,
    float viewport_h,
    float scale_factor)
{
    if (batch_count == 0u) return;
    st->pfn_cmd_bind_ds(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->pipe_layout, 0u, 1u, &desc_set, 0u, NULL);
    PushGlobals pc = { 0, 0, 0, viewport_w, viewport_h, scale_factor, batch_start + batch_start + batch_count - 1u };
    if (st->depth_format != VK_FORMAT_D16_UNORM && (flags & FLAG_OPAQUE)) {
        st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->pipe_opaque);
        st->pfn_cmd_push(cmd, st->pipe_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(pc), &pc);
        st->pfn_cmd_draw(cmd, 4u, batch_count, 0u, batch_start);
    }

    st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, alpha);
    st->pfn_cmd_push(cmd, st->pipe_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0u, (uint32_t)sizeof(pc), &pc);
    st->pfn_cmd_draw(cmd, 4u, batch_count, 0u, batch_start);
}

static void draw_post(HuiVulkan *st, VkCommandBuffer cmd, VkPipeline pipe,
                      OffscreenTarget *texture, PostParams *params) {
    params->src_w = texture->extent.width;
    params->src_h = texture->extent.height;
    st->pfn_cmd_bind_pipe(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    st->pfn_cmd_bind_ds(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, st->post_pl, 0, 1, &texture->desc_set, 0, NULL);
    st->pfn_cmd_push(cmd, st->post_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(*params), params);
    st->pfn_cmd_draw(cmd, 3, 1, 0, 0);
}

static void sample_target(HuiVulkan *st, VkCommandBuffer cmd, OffscreenTarget *texture) {
    barrier_image(st, cmd, texture->image, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

static void begin_pass(HuiVulkan *st, VkCommandBuffer cmd, VkRenderPass pass,
                       VkFramebuffer frame, VkExtent2D extent, uint32_t bg_rgba) {
    VkClearValue clear[2] = {0};
    for (uint32_t i = 0; i < 4; ++i)
        clear[0].color.float32[i] = (float)((bg_rgba >> (24u - 8u * i)) & 0xffu) / 255.0f;
    clear[1].depthStencil.depth = 1.0f;
    VkRenderPassBeginInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass, .framebuffer = frame,
        .renderArea.extent = extent,
        .clearValueCount = pass == st->copy_pass ? 1u : 2u,
        .pClearValues = clear,
    };
    st->pfn_cmd_begin_pass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = { 0, 0, (float)extent.width, (float)extent.height, 0, 1 };
    st->pfn_cmd_viewport(cmd, 0u, 1u, &vp);
    st->pfn_cmd_scissor(cmd, 0u, 1u, &info.renderArea);
}

typedef struct {
    VkPipeline alpha;
    uint32_t flags;
    VkBool32 multipass;
} ScenePlan;

// Allocate size-dependent targets before acquiring an image or resetting a
// fence. A failed allocation must not publish a frame with effects missing.
static VkResult prepare_scene(HuiVulkan *st, ScenePlan *plan, VkExtent2D extent,
                              const uint32_t *words, uint32_t count, float scale) {
    plan->alpha = st->pipe_alpha_ui;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t *w = words + (uint64_t)i * INSTANCE_WORDS;
        uint32_t kind = w[17];
        if (kind == KIND_BACKDROP_BLUR || kind == KIND_LAYER || kind == KIND_LAYER_END) {
            plan->multipass = VK_TRUE;
            plan->alpha = st->pipe_alpha;
            return ensure_post_targets(st, extent.width, extent.height, words, count, scale);
        }
        plan->alpha = alpha_for(st, plan->alpha, kind);
        plan->flags |= w[30];
    }
    return VK_SUCCESS;
}

// Leaves the root image in VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL.
static void record_scene_passes(
    HuiVulkan *st,
    VkCommandBuffer cmd,
    VkDescriptorSet desc_set,
    VkImage root_img,
    VkFramebuffer root_frame,
    VkBool32 root_ready,
    VkImage depth_img,
    VkBool32 depth_ready,
    VkExtent2D extent,
    ScenePlan plan,
    const uint32_t *instances_ptr,
    uint32_t inst_count,
    float viewport_w,
    float viewport_h,
    float scale_factor,
    uint32_t bg_rgba)
{
    VkPipeline alpha = plan.alpha;
    uint32_t flags = plan.flags;

    if (!root_ready) {
        barrier_image(st, cmd, root_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            // Wait for swapchain acquire semaphore (no-op for freshly created offscreen targets).
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    }
    if (!depth_ready) {
        barrier_image(st, cmd, depth_img, depth_aspects(st->depth_format),
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    }

    VkRect2D sc = { { 0, 0 }, extent };
    begin_pass(st, cmd, st->clear_pass, root_frame, extent, bg_rgba);
    if (!plan.multipass) {
        flush_uber_batch(st, cmd, desc_set, 0u, inst_count, flags, alpha, viewport_w, viewport_h, scale_factor);
        st->pfn_cmd_end_pass(cmd);
        return;
    }

    // Active render-target stack for nested KIND_LAYER / KIND_LAYER_END.
    VkImage stack_img[MAX_LAYER_DEPTH + 1u];
    VkFramebuffer stack_frame[MAX_LAYER_DEPTH + 1u];
    float stack_opacity[MAX_LAYER_DEPTH + 1u];
    uint32_t stack_top = 0u;
    uint32_t starts[MAX_LAYER_DEPTH + 1u] = {0};
    uint64_t panel_index = 0;
    BlurResources resources = { st->outlines.buf.mapped, st->images.buf.mapped,
        st->outlines.held, st->images.held, 0 };
    stack_img[0] = root_img;
    stack_frame[0] = root_frame;
    stack_opacity[0] = 1.0f;

    uint32_t batch_start = 0u;
    flags = 0u;
    alpha = st->pipe_alpha_ui;
    for (uint32_t i = 0; i < inst_count; i++) {
        const uint32_t *w = instances_ptr + (uint64_t)i * 32u;
        uint32_t kind = w[17];
        if (kind != KIND_BACKDROP_BLUR && kind != KIND_LAYER && kind != KIND_LAYER_END) {
            alpha = alpha_for(st, alpha, kind);
            flags |= w[30];
            continue;
        }
        flush_uber_batch(st, cmd, desc_set, batch_start, i - batch_start, flags, alpha, viewport_w, viewport_h, scale_factor);
        batch_start = i + 1u;
        flags = 0u;
        alpha = st->pipe_alpha_ui;

        if (kind == KIND_BACKDROP_BLUR) {
            uint64_t index = panel_index++;
            Backdrop *panel = &st->panels[index];
            BlurBox box = panel->box;
            if (!box.w) continue;
            backdrop_update(st->panels, index, instances_ptr, starts[stack_top], i,
                extent.width, extent.height, scale_factor, viewport_w, viewport_h, bg_rgba, resources);
            if (st->vert_spv.words != k_uber_vert_spv || st->frag_spv.words != k_uber_frag_spv)
                panel->hit = 0;
            OffscreenTarget *source = st->crops + index * 2, *horizontal = source + 1;
            PostParams pp = {.origin_x = box.sx, .origin_y = box.sy, .scale = scale_factor,
                .inset = box.x - box.sx, .clip_flags = w[30] & ~15u, .radius = box.radius};
            memcpy(pp.rect, w, 16);
            memcpy(pp.radii, w + 4, 16);
            memcpy(pp.clip, w + 24, 16);
            if (!panel->hit) {
                VkImage cur_img = stack_img[stack_top];
                st->pfn_cmd_end_pass(cmd);
                barrier_image(st, cmd, cur_img, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);

                VkImageCopy icopy = {0};
                icopy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                icopy.srcSubresource.layerCount = 1u;
                icopy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                icopy.dstSubresource.layerCount = 1u;
                icopy.srcOffset = (VkOffset3D){box.sx, box.sy, 0};
                icopy.extent.width = box.sw;
                icopy.extent.height = box.sh;
                icopy.extent.depth = 1u;
                st->pfn_cmd_copy_image(cmd, cur_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    source->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &icopy);

                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
                barrier_image(st, cmd, horizontal->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

                begin_pass(st, cmd, st->copy_pass, horizontal->frames[0], horizontal->extent, 0);
                draw_post(st, cmd, st->pipe_post_copy, source, &pp);
                st->pfn_cmd_end_pass(cmd);

                sample_target(st, cmd, horizontal);
                barrier_image(st, cmd, source->image, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
                begin_pass(st, cmd, st->load_pass, source->frames[st->frame_slot], source->extent, 0);
                VkRect2D mask = {{box.x - box.sx, box.y - box.sy}, {box.w, box.h}};
                st->pfn_cmd_scissor(cmd, 0, 1, &mask);
                pp.mode = 1;
                draw_post(st, cmd, st->pipe_post_blend, horizontal, &pp);
                st->pfn_cmd_end_pass(cmd);
                sample_target(st, cmd, source);

                barrier_image(st, cmd, cur_img, VK_IMAGE_ASPECT_COLOR_BIT,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
                begin_pass(st, cmd, st->load_pass, stack_frame[stack_top], extent, 0);
            }
            VkRect2D region = {{box.x, box.y}, {box.w, box.h}};
            st->pfn_cmd_scissor(cmd, 0, 1, &region);
            pp.mode = 3;
            draw_post(st, cmd, st->pipe_post_restore, source, &pp);
            st->pfn_cmd_scissor(cmd, 0, 1, &sc);
        } else if (kind == KIND_LAYER && stack_top < MAX_LAYER_DEPTH) {
            st->pfn_cmd_end_pass(cmd);
            OffscreenTarget *lt = &st->layer_pool[stack_top];
            stack_top += 1u;
            starts[stack_top] = i + 1;
            stack_img[stack_top] = lt->image;
            stack_frame[stack_top] = lt->frames[st->frame_slot];
            stack_opacity[stack_top] = bits_to_f32(w[18]);

            barrier_image(st, cmd, lt->image, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

            begin_pass(st, cmd, st->clear_pass, stack_frame[stack_top], extent, 0);
        } else if (kind == KIND_LAYER_END && stack_top > 0u) {
            st->pfn_cmd_end_pass(cmd);
            float layer_op = stack_opacity[stack_top];
            stack_top -= 1u;
            OffscreenTarget *lt = &st->layer_pool[stack_top];

            barrier_image(st, cmd, lt->image, VK_IMAGE_ASPECT_COLOR_BIT,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);

            begin_pass(st, cmd, st->load_pass, stack_frame[stack_top], extent, 0);

            PostParams pp = {.opacity = layer_op, .mode = 2u};
            if (w[28]) {
                pp.mode = 5u;
                memcpy(pp.rect, w, sizeof(pp.rect));
                memcpy(pp.radii, w + 20, sizeof(pp.radii));
                pp.origin_x = bits_to_f32(w[14]);
                pp.origin_y = bits_to_f32(w[15]);
                pp.scale = scale_factor;
                pp.clip_flags = w[28];
                pp.radius = w[29];
            }
            draw_post(st, cmd, st->pipe_post_blend, lt, &pp);
        }
    }

    flush_uber_batch(st, cmd, desc_set, batch_start, inst_count - batch_start, flags, alpha, viewport_w, viewport_h, scale_factor);
    st->pfn_cmd_end_pass(cmd);
}

static void load_device_procs(HuiVulkan *st) {
    VkDevice d = st->device;
    st->pfn_destroy_device      = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(d, "vkDestroyDevice");
    st->pfn_wait_idle           = (PFN_vkDeviceWaitIdle)vkGetDeviceProcAddr(d, "vkDeviceWaitIdle");
    st->pfn_create_swapchain    = (PFN_vkCreateSwapchainKHR)vkGetDeviceProcAddr(d, "vkCreateSwapchainKHR");
    st->pfn_destroy_swapchain   = (PFN_vkDestroySwapchainKHR)vkGetDeviceProcAddr(d, "vkDestroySwapchainKHR");
    st->pfn_get_swap_images     = (PFN_vkGetSwapchainImagesKHR)vkGetDeviceProcAddr(d, "vkGetSwapchainImagesKHR");
    st->pfn_acquire_next        = (PFN_vkAcquireNextImageKHR)vkGetDeviceProcAddr(d, "vkAcquireNextImageKHR");
    st->pfn_present             = (PFN_vkQueuePresentKHR)vkGetDeviceProcAddr(d, "vkQueuePresentKHR");
    st->pfn_create_image        = (PFN_vkCreateImage)vkGetDeviceProcAddr(d, "vkCreateImage");
    st->pfn_destroy_image       = (PFN_vkDestroyImage)vkGetDeviceProcAddr(d, "vkDestroyImage");
    st->pfn_img_mem_req         = (PFN_vkGetImageMemoryRequirements)vkGetDeviceProcAddr(d, "vkGetImageMemoryRequirements");
    st->pfn_bind_img_mem        = (PFN_vkBindImageMemory)vkGetDeviceProcAddr(d, "vkBindImageMemory");
    st->pfn_create_view         = (PFN_vkCreateImageView)vkGetDeviceProcAddr(d, "vkCreateImageView");
    st->pfn_destroy_view        = (PFN_vkDestroyImageView)vkGetDeviceProcAddr(d, "vkDestroyImageView");
    st->pfn_create_buffer       = (PFN_vkCreateBuffer)vkGetDeviceProcAddr(d, "vkCreateBuffer");
    st->pfn_destroy_buffer      = (PFN_vkDestroyBuffer)vkGetDeviceProcAddr(d, "vkDestroyBuffer");
    st->pfn_buf_mem_req         = (PFN_vkGetBufferMemoryRequirements)vkGetDeviceProcAddr(d, "vkGetBufferMemoryRequirements");
    st->pfn_bind_buf_mem        = (PFN_vkBindBufferMemory)vkGetDeviceProcAddr(d, "vkBindBufferMemory");
    st->pfn_alloc_mem           = (PFN_vkAllocateMemory)vkGetDeviceProcAddr(d, "vkAllocateMemory");
    st->pfn_free_mem            = (PFN_vkFreeMemory)vkGetDeviceProcAddr(d, "vkFreeMemory");
    st->pfn_map_mem             = (PFN_vkMapMemory)vkGetDeviceProcAddr(d, "vkMapMemory");
    st->pfn_unmap_mem           = (PFN_vkUnmapMemory)vkGetDeviceProcAddr(d, "vkUnmapMemory");
    st->pfn_create_shader       = (PFN_vkCreateShaderModule)vkGetDeviceProcAddr(d, "vkCreateShaderModule");
    st->pfn_destroy_shader      = (PFN_vkDestroyShaderModule)vkGetDeviceProcAddr(d, "vkDestroyShaderModule");
    st->pfn_create_dsl          = (PFN_vkCreateDescriptorSetLayout)vkGetDeviceProcAddr(d, "vkCreateDescriptorSetLayout");
    st->pfn_destroy_dsl         = (PFN_vkDestroyDescriptorSetLayout)vkGetDeviceProcAddr(d, "vkDestroyDescriptorSetLayout");
    st->pfn_create_dp           = (PFN_vkCreateDescriptorPool)vkGetDeviceProcAddr(d, "vkCreateDescriptorPool");
    st->pfn_destroy_dp          = (PFN_vkDestroyDescriptorPool)vkGetDeviceProcAddr(d, "vkDestroyDescriptorPool");
    st->pfn_alloc_ds            = (PFN_vkAllocateDescriptorSets)vkGetDeviceProcAddr(d, "vkAllocateDescriptorSets");
    st->pfn_update_ds           = (PFN_vkUpdateDescriptorSets)vkGetDeviceProcAddr(d, "vkUpdateDescriptorSets");
    st->pfn_create_pl           = (PFN_vkCreatePipelineLayout)vkGetDeviceProcAddr(d, "vkCreatePipelineLayout");
    st->pfn_destroy_pl          = (PFN_vkDestroyPipelineLayout)vkGetDeviceProcAddr(d, "vkDestroyPipelineLayout");
    st->pfn_create_pipes        = (PFN_vkCreateGraphicsPipelines)vkGetDeviceProcAddr(d, "vkCreateGraphicsPipelines");
    st->pfn_destroy_pipe        = (PFN_vkDestroyPipeline)vkGetDeviceProcAddr(d, "vkDestroyPipeline");
    st->pfn_create_cp           = (PFN_vkCreateCommandPool)vkGetDeviceProcAddr(d, "vkCreateCommandPool");
    st->pfn_destroy_cp          = (PFN_vkDestroyCommandPool)vkGetDeviceProcAddr(d, "vkDestroyCommandPool");
    st->pfn_alloc_cb            = (PFN_vkAllocateCommandBuffers)vkGetDeviceProcAddr(d, "vkAllocateCommandBuffers");
    st->pfn_begin_cb            = (PFN_vkBeginCommandBuffer)vkGetDeviceProcAddr(d, "vkBeginCommandBuffer");
    st->pfn_end_cb              = (PFN_vkEndCommandBuffer)vkGetDeviceProcAddr(d, "vkEndCommandBuffer");
    st->pfn_create_sem          = (PFN_vkCreateSemaphore)vkGetDeviceProcAddr(d, "vkCreateSemaphore");
    st->pfn_destroy_sem         = (PFN_vkDestroySemaphore)vkGetDeviceProcAddr(d, "vkDestroySemaphore");
    st->pfn_create_fence        = (PFN_vkCreateFence)vkGetDeviceProcAddr(d, "vkCreateFence");
    st->pfn_destroy_fence       = (PFN_vkDestroyFence)vkGetDeviceProcAddr(d, "vkDestroyFence");
    st->pfn_wait_fences         = (PFN_vkWaitForFences)vkGetDeviceProcAddr(d, "vkWaitForFences");
    st->pfn_reset_fences        = (PFN_vkResetFences)vkGetDeviceProcAddr(d, "vkResetFences");
    st->pfn_fence_status        = (PFN_vkGetFenceStatus)vkGetDeviceProcAddr(d, "vkGetFenceStatus");
    st->pfn_create_queries      = (PFN_vkCreateQueryPool)vkGetDeviceProcAddr(d, "vkCreateQueryPool");
    st->pfn_destroy_queries     = (PFN_vkDestroyQueryPool)vkGetDeviceProcAddr(d, "vkDestroyQueryPool");
    st->pfn_query_results       = (PFN_vkGetQueryPoolResults)vkGetDeviceProcAddr(d, "vkGetQueryPoolResults");
    st->pfn_cmd_reset_queries   = (PFN_vkCmdResetQueryPool)vkGetDeviceProcAddr(d, "vkCmdResetQueryPool");
    st->pfn_cmd_stamp           = (PFN_vkCmdWriteTimestamp)vkGetDeviceProcAddr(d, "vkCmdWriteTimestamp");
    st->pfn_queue_submit        = (PFN_vkQueueSubmit)vkGetDeviceProcAddr(d, "vkQueueSubmit");
    st->pfn_cmd_barrier         = (PFN_vkCmdPipelineBarrier)vkGetDeviceProcAddr(d, "vkCmdPipelineBarrier");
    st->pfn_create_pass         = (PFN_vkCreateRenderPass)vkGetDeviceProcAddr(d, "vkCreateRenderPass");
    st->pfn_destroy_pass        = (PFN_vkDestroyRenderPass)vkGetDeviceProcAddr(d, "vkDestroyRenderPass");
    st->pfn_create_frame        = (PFN_vkCreateFramebuffer)vkGetDeviceProcAddr(d, "vkCreateFramebuffer");
    st->pfn_destroy_frame       = (PFN_vkDestroyFramebuffer)vkGetDeviceProcAddr(d, "vkDestroyFramebuffer");
    st->pfn_cmd_begin_pass      = (PFN_vkCmdBeginRenderPass)vkGetDeviceProcAddr(d, "vkCmdBeginRenderPass");
    st->pfn_cmd_end_pass        = (PFN_vkCmdEndRenderPass)vkGetDeviceProcAddr(d, "vkCmdEndRenderPass");
    st->pfn_cmd_bind_pipe       = (PFN_vkCmdBindPipeline)vkGetDeviceProcAddr(d, "vkCmdBindPipeline");
    st->pfn_cmd_bind_ds         = (PFN_vkCmdBindDescriptorSets)vkGetDeviceProcAddr(d, "vkCmdBindDescriptorSets");
    st->pfn_cmd_push            = (PFN_vkCmdPushConstants)vkGetDeviceProcAddr(d, "vkCmdPushConstants");
    st->pfn_cmd_viewport        = (PFN_vkCmdSetViewport)vkGetDeviceProcAddr(d, "vkCmdSetViewport");
    st->pfn_cmd_scissor         = (PFN_vkCmdSetScissor)vkGetDeviceProcAddr(d, "vkCmdSetScissor");
    st->pfn_create_sampler      = (PFN_vkCreateSampler)vkGetDeviceProcAddr(d, "vkCreateSampler");
    st->pfn_destroy_sampler     = (PFN_vkDestroySampler)vkGetDeviceProcAddr(d, "vkDestroySampler");
    st->pfn_cmd_draw            = (PFN_vkCmdDraw)vkGetDeviceProcAddr(d, "vkCmdDraw");
    st->pfn_cmd_copy_image      = (PFN_vkCmdCopyImage)vkGetDeviceProcAddr(d, "vkCmdCopyImage");
    st->pfn_cmd_copy_img_to_buf = (PFN_vkCmdCopyImageToBuffer)vkGetDeviceProcAddr(d, "vkCmdCopyImageToBuffer");
}

static VkResult open_surface(HuiVulkan *st) {
    HuiVulkanSurface p = st->platform;
    if (!p.create) return VK_ERROR_SURFACE_LOST_KHR;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult r = p.create(st->instance, p.display, p.window, &surface);
    if (r != VK_SUCCESS) return r;
    if (!surface) return VK_ERROR_SURFACE_LOST_KHR;
    st->surface = surface;
    return VK_SUCCESS;
}

// The first device with a queue that draws and, for a window, presents to its surface.
static VkBool32 pick_device(HuiVulkan *st) {
    PFN_vkEnumeratePhysicalDevices pfn_enum =
        (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(st->instance, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pfn_qfp =
        (PFN_vkGetPhysicalDeviceQueueFamilyProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties pfn_mp =
        (PFN_vkGetPhysicalDeviceMemoryProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceMemoryProperties");

    PFN_vkGetPhysicalDeviceProperties pfn_props =
        (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceProperties");

    VkPhysicalDevice devs[16];
    uint32_t dev_count = 16u;
    if (pfn_enum(st->instance, &dev_count, devs) < 0) return VK_FALSE;
    for (uint32_t d = 0; d < dev_count; d++) {
        VkPhysicalDeviceProperties props;
        pfn_props(devs[d], &props);
        if (props.apiVersion < VK_API_VERSION_1_1) continue;
        st->phys = devs[d];
        st->depth_format = pick_depth(st);
        if (!st->depth_format) continue;
        VkQueueFamilyProperties qps[16];
        uint32_t qcount = 16u;
        pfn_qfp(devs[d], &qcount, qps);
        for (uint32_t q = 0; q < qcount; q++) {
            VkBool32 fits = (qps[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
            if (fits && st->surface && st->pfn_surface_support(devs[d], q, st->surface, &fits) != VK_SUCCESS) fits = VK_FALSE;
            if (!fits) continue;
            // Surface format queries require presentation support on this device.
            if (pick_format(st) != VK_SUCCESS) break;
            st->queue_family = q;
            st->stamp_bits = qps[q].timestampValidBits;
            st->stamp_ns = props.limits.timestampPeriod;
            pfn_mp(st->phys, &st->mem_props);
            return VK_TRUE;
        }
    }
    return VK_FALSE;
}

// The extension that relates the GPU's clock to the one input and presentation times are in, or
// NULL when the device has none.
static const char *clock_extension(HuiVulkan *st) {
    static const char *names[2] = { "VK_KHR_calibrated_timestamps", "VK_EXT_calibrated_timestamps" };
    static const char *domains[2] = {
        "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR", "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT"
    };
    PFN_vkEnumerateDeviceExtensionProperties pfn_exts = (PFN_vkEnumerateDeviceExtensionProperties)
        vkGetInstanceProcAddr(st->instance, "vkEnumerateDeviceExtensionProperties");
    uint32_t count = 0;
    if (pfn_exts(st->phys, NULL, &count, NULL) != VK_SUCCESS) return NULL;
    VkExtensionProperties *exts = (VkExtensionProperties *)calloc(count + 1u, sizeof(*exts));
    if (!exts) return NULL;
    if (pfn_exts(st->phys, NULL, &count, exts) < 0) count = 0;
    const char *found = NULL;
    for (uint32_t i = 0; i < count; ++i) {
        if (!strcmp(exts[i].extensionName, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME))
            st->driver_properties = VK_TRUE;
    }
    for (uint32_t n = 0; st->surface && st->stamp_bits && n < 2u && !found; n++) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(exts[i].extensionName, names[n]) != 0) continue;
            PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT pfn_domains =
                (PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsEXT)vkGetInstanceProcAddr(st->instance, domains[n]);
            VkTimeDomainEXT have[8];
            uint32_t have_count = 8u, wanted = 0;
            if (!pfn_domains || pfn_domains(st->phys, &have_count, have) < 0) break;
            for (uint32_t d = 0; d < have_count; d++) {
                if (have[d] == VK_TIME_DOMAIN_DEVICE_EXT) wanted |= 1u;
                if (have[d] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT) wanted |= 2u;
            }
            if (wanted == 3u) found = names[n];
            break;
        }
    }
    free(exts);
    return found;
}

static VkResult create_frame_layout(HuiVulkan *st) {
    // Binding 0 = Instance SSBO, binding 1 = OutlineStore SSBO, binding 2 = ImageStore SSBO.
    VkDescriptorSetLayoutBinding bindings[3];
    memset(bindings, 0, sizeof(bindings));
    for (uint32_t i = 0; i < 3u; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    bindings[0].stageFlags |= VK_SHADER_STAGE_VERTEX_BIT;

    VkDescriptorSetLayoutCreateInfo dslci = {0};
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 3;
    dslci.pBindings = bindings;
    VkResult r = st->pfn_create_dsl(st->device, &dslci, NULL, &st->desc_layout);
    if (r != VK_SUCCESS) return r;

    VkDescriptorPoolSize pool_sz = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3u * MAX_FRAMES_IN_FLIGHT };
    VkDescriptorPoolCreateInfo dpci = {0};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = MAX_FRAMES_IN_FLIGHT;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &pool_sz;
    r = st->pfn_create_dp(st->device, &dpci, NULL, &st->desc_pool);
    if (r != VK_SUCCESS) return r;

    VkPushConstantRange pcr = {
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        0,
        (uint32_t)sizeof(PushGlobals),
    };
    VkPipelineLayoutCreateInfo plci = {0};
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &st->desc_layout;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    r = st->pfn_create_pl(st->device, &plci, NULL, &st->pipe_layout);
    if (r != VK_SUCCESS) return r;

    VkCommandPoolCreateInfo cpci = {0};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = st->queue_family;
    return st->pfn_create_cp(st->device, &cpci, NULL, &st->cmd_pool);
}

static VkResult open_slot(HuiVulkan *st, FrameSlot *slot) {
    VkDescriptorSetAllocateInfo dsai = {0};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = st->desc_pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &st->desc_layout;
    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = st->cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkSemaphoreCreateInfo smci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };

    VkResult r = st->pfn_alloc_ds(st->device, &dsai, &slot->desc_set);
    if (r == VK_SUCCESS) r = st->pfn_alloc_cb(st->device, &cbai, &slot->cmd);
    if (r == VK_SUCCESS) r = st->pfn_create_sem(st->device, &smci, NULL, &slot->img_avail);
    if (r == VK_SUCCESS) r = st->pfn_create_fence(st->device, &fci, NULL, &slot->retired);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &slot->instances, 0);
    if (r == VK_SUCCESS && (st->surface ? st->pfn_calibrate != NULL : st->stamp_bits != 0u)) {
        VkQueryPoolCreateInfo qpci = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2, 0 };
        r = st->pfn_create_queries(st->device, &qpci, NULL, &slot->stamps);
    }
    if (r != VK_SUCCESS) return r;
    slot->shadow = (uint32_t *)malloc((size_t)slot->instances.capacity);
    if (!slot->shadow) return VK_ERROR_OUT_OF_HOST_MEMORY;
    bind_buffer(st, slot, 0, &slot->instances);
    bind_buffer(st, slot, 1, &st->outlines.buf);
    bind_buffer(st, slot, 2, &st->images.buf);
    return VK_SUCCESS;
}

static VkResult ensure_still(HuiVulkan *st) {
    VkExtent2D ext = { st->width, st->height };
    if (st->still_extent.width == ext.width && st->still_extent.height == ext.height) return VK_SUCCESS;
    VkResult r = st->pfn_wait_idle(st->device);
    if (r != VK_SUCCESS) return r;
    destroy_targets(st);
    r = create_targets(st, ext, 0);
    if (r == VK_SUCCESS) st->still_extent = ext;
    else destroy_targets(st);
    return r;
}

// The ticks from `from` to `to`, of which the device keeps `stamp_bits` bits.
static double ticks_ns(const HuiVulkan *st, uint64_t from, uint64_t to) {
    uint64_t mask = st->stamp_bits >= 64u ? ~0ull : (1ull << st->stamp_bits) - 1u;
    return (double)((to - from) & mask) * (double)st->stamp_ns;
}

// Records when the GPU drew the frame in `slot`, once it is done with it.
static void trace_finished(HuiVulkan *st, FrameSlot *slot) {
    if (!slot->traced || st->pfn_fence_status(st->device, slot->retired) != VK_SUCCESS) return;
    uint64_t seq = slot->traced, ticks[2], clocks[2], deviation;
    slot->traced = 0;
    atomic_fetch_sub(&st->trace->in_flight, 1);
    VkCalibratedTimestampInfoEXT infos[2] = {
        { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL, VK_TIME_DOMAIN_DEVICE_EXT },
        { VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT, NULL, VK_TIME_DOMAIN_CLOCK_MONOTONIC_EXT },
    };
    if (!slot->stamps
        || st->pfn_query_results(st->device, slot->stamps, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS
        || st->pfn_calibrate(st->device, 2, infos, clocks, &deviation) != VK_SUCCESS) return;
    TimingSlot *timing = trace_slot(st->trace, seq);
    for (uint32_t i = 0; i < 2u; i++) {
        double age_ns = ticks_ns(st, ticks[i], clocks[0]);
        if (age_ns < (double)clocks[1])
            trace_publish(&timing->command[GPU_START_US - SCHEDULED_US + i], seq, (clocks[1] - (uint64_t)age_ns) / 1000u);
    }
}

// Format changes leave the descriptor layouts, slots, and uploads intact.
static void destroy_pipelines(HuiVulkan *st) {
    VkPipeline *pipes[] = {
        &st->pipe_opaque, &st->pipe_alpha, &st->pipe_alpha_ui, &st->pipe_alpha_paint,
        &st->pipe_post_copy, &st->pipe_post_blend, &st->pipe_post_restore,
    };
    for (size_t i = 0; i < sizeof(pipes) / sizeof(*pipes); ++i) {
        if (*pipes[i]) st->pfn_destroy_pipe(st->device, *pipes[i], NULL);
        *pipes[i] = VK_NULL_HANDLE;
    }
    VkRenderPass *passes[] = { &st->clear_pass, &st->load_pass, &st->copy_pass };
    for (size_t i = 0; i < sizeof(passes) / sizeof(*passes); ++i) {
        if (*passes[i]) st->pfn_destroy_pass(st->device, *passes[i], NULL);
        *passes[i] = VK_NULL_HANDLE;
    }
}

// Destroys the device and everything made from it. Works after VK_ERROR_DEVICE_LOST too.
static void close_device(HuiVulkan *st) {
    if (!st->device) return;
    VkDevice d = st->device;
    st->pfn_wait_idle(d);
    destroy_targets(st);
    destroy_pipelines(st);
    if (st->post_pl) st->pfn_destroy_pl(d, st->post_pl, NULL);
    if (st->post_dsl) st->pfn_destroy_dsl(d, st->post_dsl, NULL);
    if (st->post_sampler) st->pfn_destroy_sampler(d, st->post_sampler, NULL);
    destroy_mapped_buffer(st, &st->outlines.buf);
    destroy_mapped_buffer(st, &st->images.buf);
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
        FrameSlot *slot = &st->slots[i];
        trace_finished(st, slot);
        if (slot->traced) atomic_fetch_sub(&st->trace->in_flight, 1);
        if (slot->stamps) st->pfn_destroy_queries(d, slot->stamps, NULL);
        destroy_mapped_buffer(st, &slot->instances);
        if (slot->img_avail) st->pfn_destroy_sem(d, slot->img_avail, NULL);
        if (slot->retired) st->pfn_destroy_fence(d, slot->retired, NULL);
        free(slot->shadow);
    }
    if (st->cmd_pool) st->pfn_destroy_cp(d, st->cmd_pool, NULL);
    if (st->pipe_layout) st->pfn_destroy_pl(d, st->pipe_layout, NULL);
    if (st->desc_pool) st->pfn_destroy_dp(d, st->desc_pool, NULL);
    if (st->desc_layout) st->pfn_destroy_dsl(d, st->desc_layout, NULL);
    st->pfn_destroy_device(d, NULL);
    memset(&st->device, 0, sizeof(*st) - offsetof(HuiVulkan, device));
}

static VkResult create_pipelines(HuiVulkan *st) {
    VkResult r = create_pass(st, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_TRUE, &st->clear_pass);
    if (r == VK_SUCCESS) r = create_pass(st, VK_ATTACHMENT_LOAD_OP_LOAD, VK_TRUE, &st->load_pass);
    if (r == VK_SUCCESS) r = create_pass(st, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_FALSE, &st->copy_pass);
    if (r != VK_SUCCESS) return r;
    // Keep the original result, especially device loss during a format
    // change. Each successfully created module is released exactly once.
    ShaderModules shaders = {0};
    const struct { VkShaderModule *out; Spirv source; } jobs[] = {
        { &shaders.vert, st->vert_spv },
        { &shaders.frag, st->frag_spv },
        { &shaders.opaque_vs, { k_opaque_vert_spv, sizeof(k_opaque_vert_spv) } },
        { &shaders.opaque_fs, { k_opaque_frag_spv, sizeof(k_opaque_frag_spv) } },
        { &shaders.ui_fs, { k_ui_frag_spv, sizeof(k_ui_frag_spv) } },
        { &shaders.paint_fs, { k_paint_frag_spv, sizeof(k_paint_frag_spv) } },
        { &shaders.post_vs, { k_post_vert_spv, sizeof(k_post_vert_spv) } },
        { &shaders.post_fs, { k_post_frag_spv, sizeof(k_post_frag_spv) } },
    };
    size_t created = 0;
    for (; created < sizeof(jobs) / sizeof(*jobs); ++created) {
        Spirv spv = jobs[created].source;
        VkShaderModuleCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
            .codeSize = spv.len, .pCode = spv.words,
        };
        r = st->pfn_create_shader(st->device, &info, NULL, jobs[created].out);
        if (r != VK_SUCCESS) break;
    }
    if (r == VK_SUCCESS) r = create_graphics_pipelines(st, &shaders);
    if (r == VK_SUCCESS) r = create_post_pipelines(st, &shaders);
    for (size_t i = 0; i < created; ++i) st->pfn_destroy_shader(st->device, *jobs[i].out, NULL);
    return r;
}

// A new device, with none of the outlines, images or instances an earlier one held.
static VkResult open_device(HuiVulkan *st) {
    if (!pick_device(st)) return VK_ERROR_INITIALIZATION_FAILED;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = st->queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    const char *dev_exts[2];
    uint32_t ext_count = 0;
    if (st->surface) dev_exts[ext_count++] = "VK_KHR_swapchain";
    const char *clocks = clock_extension(st);
    if (clocks) dev_exts[ext_count++] = clocks;
    VkDeviceCreateInfo dci = {0};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = ext_count;
    dci.ppEnabledExtensionNames = dev_exts;
    PFN_vkCreateDevice pfn_create_dev =
        (PFN_vkCreateDevice)vkGetInstanceProcAddr(st->instance, "vkCreateDevice");
    VkResult r = pfn_create_dev(st->phys, &dci, NULL, &st->device);
    if (r != VK_SUCCESS) {
        st->device = NULL;
        return r;
    }
    load_device_procs(st);
    if (clocks) {
        st->pfn_calibrate = (PFN_vkGetCalibratedTimestampsEXT)vkGetDeviceProcAddr(
            st->device, clocks[3] == 'K' ? "vkGetCalibratedTimestampsKHR" : "vkGetCalibratedTimestampsEXT");
    }
    ((PFN_vkGetDeviceQueue)vkGetDeviceProcAddr(st->device, "vkGetDeviceQueue"))(
        st->device, st->queue_family, 0, &st->queue);

    r = create_frame_layout(st);
    if (r == VK_SUCCESS) r = create_post_layout(st);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &st->outlines.buf, 0);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &st->images.buf, 0);
    for (uint32_t i = 0; r == VK_SUCCESS && i < MAX_FRAMES_IN_FLIGHT; i++) {
        r = open_slot(st, &st->slots[i]);
    }
    return r == VK_SUCCESS ? create_pipelines(st) : r;
}

static void close_surface(HuiVulkan *st) {
    if (st->surface) st->pfn_destroy_surface(st->instance, st->surface, NULL);
    st->surface = 0;
}

static int keep_spirv(Spirv *out, const void *ptr, uint64_t len, const uint32_t *own, size_t own_len) {
    if ((len && !ptr) || len > SIZE_MAX) return -1;
    if (!len || (len == own_len && memcmp(ptr, own, own_len) == 0)) {
        *out = (Spirv){ own, own_len };
        return 0;
    }
    if (len % sizeof(uint32_t)) return -1;
    uint32_t *copy = malloc((size_t)len);
    if (!copy) return -1;
    memcpy(copy, ptr, (size_t)len);
    *out = (Spirv){ copy, (size_t)len };
    return 0;
}

HUI_VULKAN_API void hui_vulkan_destroy(HuiVulkan *st) {
    if (!st) return;
    close_device(st);
    if (st->instance) {
        close_surface(st);
        st->pfn_destroy_instance(st->instance, NULL);
    }
    if (st->vert_spv.words != k_uber_vert_spv) free((void *)st->vert_spv.words);
    if (st->frag_spv.words != k_uber_frag_spv) free((void *)st->frag_spv.words);
    trace_release(st->trace);
    free(st);
}

HUI_VULKAN_API HuiVulkan *hui_vulkan_create(HuiVulkanSurface surface,
    const uint8_t *vert_spv_ptr, uint64_t vert_spv_len,
    const uint8_t *frag_spv_ptr, uint64_t frag_spv_len)
{
    HuiVulkan *st = (HuiVulkan *)calloc(1, sizeof(HuiVulkan));
    if (!st) return NULL;
    if (surface.create) {
        if (!surface.extension || !surface.extension[0] || strlen(surface.extension) >= sizeof(st->extension)) {
            free(st);
            return NULL;
        }
        strcpy(st->extension, surface.extension);
        st->platform = surface;
        st->platform.extension = st->extension;
    } else if (surface.extension || surface.display || surface.window) {
        free(st);
        return NULL;
    }
    st->width = 1u;
    st->height = 1u;
    if (keep_spirv(&st->vert_spv, vert_spv_ptr, vert_spv_len, k_uber_vert_spv, sizeof(k_uber_vert_spv)) != 0
        || keep_spirv(&st->frag_spv, frag_spv_ptr, frag_spv_len, k_uber_frag_spv, sizeof(k_uber_frag_spv)) != 0) {
        hui_vulkan_destroy(st);
        return NULL;
    }

    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "hirsel-ui";
    app.applicationVersion = 1;
    app.pEngineName = "hirsel-ui-vulkan";
    app.engineVersion = 1;
    app.apiVersion = VK_API_VERSION_1_1;
    const char *exts[2] = { VK_KHR_SURFACE_EXTENSION_NAME, st->extension };
    VkInstanceCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (surface.create) {
        ici.enabledExtensionCount = 2;
        ici.ppEnabledExtensionNames = exts;
    }
    if (vkCreateInstance(&ici, NULL, &st->instance) != VK_SUCCESS) {
        st->instance = NULL;
        hui_vulkan_destroy(st);
        return NULL;
    }
    st->pfn_destroy_instance = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(st->instance, "vkDestroyInstance");
    st->pfn_format_props = (PFN_vkGetPhysicalDeviceFormatProperties)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceFormatProperties");
    st->pfn_surface_support = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
    st->pfn_destroy_surface  = (PFN_vkDestroySurfaceKHR)vkGetInstanceProcAddr(st->instance, "vkDestroySurfaceKHR");
    st->pfn_surf_caps        = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
    st->pfn_surf_fmts        = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    st->pfn_surf_modes       = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");

    if ((surface.create && open_surface(st) != VK_SUCCESS) || open_device(st) != VK_SUCCESS) {
        hui_vulkan_destroy(st);
        return NULL;
    }
    return st;
}

// On a new window the queue may have changed, or just the attachment
// format. Only queue or device loss requires discarding the upload stores.
static VkResult bind_device(HuiVulkan *st, VkBool32 *reupload) {
    VkResult r;
    if (st->device) {
        VkBool32 fits = VK_FALSE;
        r = st->pfn_surface_support(st->phys, st->queue_family, st->surface, &fits);
        if (r == VK_SUCCESS && fits) {
            VkFormat previous = st->swap_format;
            r = pick_format(st);
            if (r == VK_SUCCESS && (previous != st->swap_format || !st->clear_pass)) {
                destroy_pipelines(st);
                r = create_pipelines(st);
                if (r != VK_SUCCESS) destroy_pipelines(st);
            }
            if (r != VK_ERROR_DEVICE_LOST) return r;
        } else if (r != VK_SUCCESS && r != VK_ERROR_DEVICE_LOST) {
            return r;
        }
        close_device(st);
    }
    *reupload = VK_TRUE;
    r = open_device(st);
    if (r != VK_SUCCESS) close_device(st);
    return r;
}

static void release_window(HuiVulkan *st) {
    close_surface(st);
    st->platform = (HuiVulkanSurface){0};
    st->refresh_us = st->nominal_us = st->refresh_at_us = 0;
}

// A failed replacement always leaves a detached windowed renderer. A later
// submit cannot retry a dead callback or draw with a partial pipeline set.
static VkResult bind_surface(HuiVulkan *st, VkBool32 *reupload) {
    VkResult r = open_surface(st);
    if (r == VK_SUCCESS) r = bind_device(st, reupload);
    if (r != VK_SUCCESS) release_window(st);
    return r;
}

HUI_VULKAN_API void hui_vulkan_detach(HuiVulkan *st) {
    if (!st || !st->platform.create) return;
    if (st->device) {
        if (st->pfn_wait_idle(st->device) == VK_SUCCESS) {
            for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) trace_finished(st, &st->slots[i]);
            destroy_targets(st);
        } else {
            // Defer reopening until a live window is attached.
            close_device(st);
        }
    }
    release_window(st);
    st->timing = NULL;
}

HUI_VULKAN_API int32_t hui_vulkan_attach(HuiVulkan *st, HuiVulkanSurface surface) {
    if (!st || !st->extension[0] || st->platform.create ||
        !surface.create || !surface.extension || strcmp(surface.extension, st->extension))
        return VK_ERROR_INITIALIZATION_FAILED;
    st->platform = surface;
    st->platform.extension = st->extension;
    VkBool32 reupload = VK_FALSE;
    VkResult r = bind_surface(st, &reupload);
    if (r != VK_SUCCESS) return r < 0 ? r : VK_ERROR_INITIALIZATION_FAILED;
    st->losses = 0;
    return reupload ? HUI_VULKAN_REUPLOAD : HUI_VULKAN_RETAINED;
}

// The next frame is drawn at this size, in pixels.
HUI_VULKAN_API int32_t hui_vulkan_resize(HuiVulkan *st, uint32_t width, uint32_t height) {
    if (!st) return -1;
    if (width == 0u) width = 1u;
    if (height == 0u) height = 1u;
    if (st->width != width || st->height != height) st->swap_stale = VK_TRUE;
    st->width = width;
    st->height = height;
    return 0;
}

// `texels` is the whole outline store. Only the words added since the last call are sent.
HUI_VULKAN_API int32_t hui_vulkan_upload_outlines(HuiVulkan *st, const uint32_t *texels_ptr, uint64_t texels_len) {
    if (!st || !st->device) return -1;
    return send_words(st, &st->outlines, 1, texels_ptr, texels_len, NULL, 0u);
}

HUI_VULKAN_API int32_t hui_vulkan_upload_images(
    HuiVulkan *st, const uint32_t *pixels_ptr, uint64_t pixels_len, const uint64_t *edited_ptr, uint64_t edited_len
) {
    if (!st || !st->device) return -1;
    return send_words(st, &st->images, 2, pixels_ptr, pixels_len, edited_ptr, edited_len);
}

HUI_VULKAN_API uint64_t hui_vulkan_uploaded_bytes(HuiVulkan *st) {
    return st ? st->uploaded_bytes : 0u;
}

// Transfer-compatible UNORM and sRGB formats have identical channel layout.
static void copy_to_surface(HuiVulkan *st, VkCommandBuffer cmd, VkImage src, VkImage dst) {
    barrier_image(st, cmd, src, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    barrier_image(st, cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkImageCopy copy = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .extent = { st->swap_extent.width, st->swap_extent.height, 1 },
    };
    st->pfn_cmd_copy_image(cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &copy);
    barrier_image(st, cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
}

// Submits a frame for the window, or without one into `still`, which nothing waits for.
static VkResult draw_frame(
    HuiVulkan *st, VkBool32 windowed,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    if (instances_len % INSTANCE_WORDS || instances_len / INSTANCE_WORDS > UINT32_MAX ||
        (instances_len && !instances_ptr)) return VK_ERROR_INITIALIZATION_FAILED;
    FrameSlot *slot = &st->slots[st->frame_slot];
    VkResult r = windowed ? VK_SUCCESS : ensure_still(st);
    if (r != VK_SUCCESS) return r;
    r = st->pfn_wait_fences(st->device, 1, &slot->retired, VK_TRUE, ~0ULL);
    if (r == VK_SUCCESS) trace_finished(st, slot);
    if (r == VK_SUCCESS) r = write_instances(st, slot, instances_ptr, instances_len);
    if (r != VK_SUCCESS) return r;
    VkExtent2D extent = windowed ? st->swap_extent : st->still_extent;
    uint32_t count = (uint32_t)(instances_len / INSTANCE_WORDS);
    ScenePlan plan = {0};
    r = prepare_scene(st, &plan, extent, instances_ptr, count, scale_factor);
    if (r != VK_SUCCESS) return r;
    if (windowed && !st->timing) st->timing = trace_frame(st->trace, st->uploaded_bytes);
    TimingSlot *timing = windowed ? st->timing : NULL;
    if (timing) timing->row[ACQUIRE_START_US] = trace_us();

    // A window nobody can see may never give an image back, and input still has to be read.
    uint32_t img = 0;
    VkResult acquired = !windowed ? VK_SUCCESS : st->pfn_acquire_next(
        st->device, st->swapchain, ACQUIRE_TIMEOUT_NS, slot->img_avail, 0, &img);
    if (timing) timing->row[DRAWABLE_US] = trace_us();
    if (acquired == VK_SUBOPTIMAL_KHR) st->swap_stale = VK_TRUE;
    else if (acquired != VK_SUCCESS) return acquired;

    VkCommandBuffer cmd = slot->cmd;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    r = st->pfn_begin_cb(cmd, &cbbi);
    if (r != VK_SUCCESS) return r;
    VkBool32 stamped = (timing || !windowed) && slot->stamps;
    slot->untold = VK_FALSE;
    if (stamped) {
        st->pfn_cmd_reset_queries(cmd, slot->stamps, 0, 2);
        st->pfn_cmd_stamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, slot->stamps, 0);
    }
    uint32_t s = st->frame_slot;
    VkBool32 direct = windowed && !st->copy_present;
    record_scene_passes(st, cmd, slot->desc_set,
        direct ? st->swap_images[img] : st->still[s].image,
        direct ? st->swap_frames[img][s] : st->still[s].frames[s],
        !windowed && st->depth_ready[s], st->depth_image[s], st->depth_ready[s],
        extent, plan, instances_ptr, count, viewport_w, viewport_h, scale_factor, bg_rgba);
    st->depth_ready[s] = VK_TRUE;
    if (windowed && st->copy_present) copy_to_surface(st, cmd, st->still[s].image, st->swap_images[img]);
    if (direct) barrier_image(st, cmd, st->swap_images[img], VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
    if (stamped) st->pfn_cmd_stamp(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, slot->stamps, 1);
    r = st->pfn_end_cb(cmd);
    if (r == VK_SUCCESS) r = st->pfn_reset_fences(st->device, 1, &slot->retired);
    if (r != VK_SUCCESS) return r;

    VkPipelineStageFlags wait_stage = st->copy_present
        ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = windowed ? 1u : 0u;
    si.pWaitSemaphores = &slot->img_avail;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = windowed ? 1u : 0u;
    si.pSignalSemaphores = &st->render_done[img];
    if (timing) {
        timing->row[PRESENTATION_MODE] = st->present_mode == VK_PRESENT_MODE_FIFO_KHR ? 1u : 2u;
        // A frame drawn again for a new swapchain is timed from its last submission alone.
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++) {
            if (st->slots[i].traced != timing->row[SEQ]) continue;
            st->slots[i].traced = 0;
            atomic_fetch_sub(&st->trace->in_flight, 1);
        }
        slot->traced = timing->row[SEQ];
        trace_commit(st->trace, timing);
    }
    r = st->pfn_queue_submit(st->queue, 1, &si, slot->retired);
    if (r != VK_SUCCESS) return r;
    if (!windowed) st->last_still_slot = s;
    slot->untold = stamped && !windowed;
    st->frame_slot = (st->frame_slot + 1u) % MAX_FRAMES_IN_FLIGHT;
    if (!windowed) return VK_SUCCESS;

    VkPresentInfoKHR pi = {0};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &st->render_done[img];
    pi.swapchainCount = 1;
    pi.pSwapchains = &st->swapchain;
    pi.pImageIndices = &img;
    r = st->pfn_present(st->queue, &pi);
    if (r != VK_SUBOPTIMAL_KHR) return r;
    st->swap_stale = VK_TRUE;
    return VK_SUCCESS;
}

static int32_t try_frame(
    HuiVulkan *st,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    for (uint32_t tries = 0; tries < 3u; tries++) {
        VkResult r = VK_SUCCESS;
        if (!st->swapchain || st->swap_stale) {
            r = st->pfn_wait_idle(st->device);
            if (r == VK_SUCCESS) r = create_swapchain_resources(st);
        }
        if (r == VK_SUCCESS) {
            r = draw_frame(st, VK_TRUE, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
        }
        if (r == VK_SUCCESS) {
            st->losses = 0;
            return HUI_VULKAN_SHOWN;
        }
        if (r == VK_TIMEOUT || r == VK_NOT_READY) return HUI_VULKAN_NOT_SHOWN;
        if (r == VK_ERROR_OUT_OF_DATE_KHR) {
            st->swap_stale = VK_TRUE;
            continue;
        }
        if (r != VK_ERROR_SURFACE_LOST_KHR && r != VK_ERROR_DEVICE_LOST) return r;
        if (++st->losses > MAX_LOSSES) return r;
        if (r == VK_ERROR_SURFACE_LOST_KHR) r = st->pfn_wait_idle(st->device);
        if (r == VK_ERROR_DEVICE_LOST) close_device(st);
        else if (r == VK_SUCCESS) destroy_targets(st);
        else return r;
        close_surface(st);
        VkBool32 reupload = VK_FALSE;
        r = bind_surface(st, &reupload);
        if (r != VK_SUCCESS) return r;
        if (reupload) return HUI_VULKAN_NOT_SHOWN;
    }
    return HUI_VULKAN_NOT_SHOWN;
}

HUI_VULKAN_API int32_t hui_vulkan_submit_frame(
    HuiVulkan *st,
    const uint32_t *instances_ptr, uint64_t instances_len,
    float viewport_w, float viewport_h, float scale_factor,
    uint32_t bg_rgba)
{
    if (!st) return -1;
    if (st->extension[0] && !st->surface) return HUI_VULKAN_NOT_SHOWN;
    if (!st->device || !st->clear_pass) return -1;
    if (!st->extension[0]) {
        return draw_frame(st, VK_FALSE, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
    }
    st->timing = NULL;
    int32_t shown = try_frame(st, instances_ptr, instances_len, viewport_w, viewport_h, scale_factor, bg_rgba);
    // A frame that got nowhere can be a hitch too.
    if (st->timing && !st->timing->row[COMMIT_US])
        trace_detect(st->trace, st->timing->row[SEQ], st->timing->start, trace_us());
    if (shown == HUI_VULKAN_SHOWN && st->trace && st->trace->alone) {
        FrameSlot *last = &st->slots[(st->frame_slot + MAX_FRAMES_IN_FLIGHT - 1u) % MAX_FRAMES_IN_FLIGHT];
        VkResult r = st->pfn_wait_fences(st->device, 1u, &last->retired, VK_TRUE, ~0ULL);
        if (r != VK_SUCCESS) return r;
        trace_finished(st, last);
    }
    return shown;
}

// ---- The frame recorder, which only a traced pump opens ----

// Opens the recorder for a run, all of whose frames it keeps. 0 when it did.
HUI_VULKAN_API int32_t hui_vulkan_trace_run(HuiVulkan *st, uint64_t frames, uint32_t alone) {
    if (!st || st->trace || !frames) return -1;
    st->trace = trace_new(st->uploaded_bytes, frames);
    if (!st->trace) return -2;
    st->trace->alone = alone != 0u;
    return 0;
}

HUI_VULKAN_API void hui_vulkan_trace_shown(HuiVulkan *st, uint64_t seq, uint64_t display,
                             uint64_t callback, uint64_t refresh, uint64_t nominal) {
    if (!st || !st->trace || !seq) return;
    TimingSlot *timing = trace_slot(st->trace, seq);
    trace_publish(&timing->callback, seq, callback);
    if (trace_publish(&timing->display, seq, display)) trace_detect(st->trace, seq, timing->start, display);
    st->refresh_us = refresh;
    st->nominal_us = nominal;
    st->refresh_at_us = callback;
}

HUI_VULKAN_API uint64_t hui_vulkan_trace_begin(HuiVulkan *st, uint32_t seen) {
    if (!st) return 0;
    if (!st->trace) {
        st->trace = trace_new(st->uploaded_bytes, 0);
        if (!st->trace) return 0;
    }
    FrameTrace *t = st->trace;
    t->unseen = !seen;
    for (uint32_t i = 0; st->device && i < MAX_FRAMES_IN_FLIGHT; i++) trace_finished(st, &st->slots[i]);
    trace_begin(t);
    uint64_t now = t->pending[POLL_US];
    if (now - st->refresh_at_us < 250000u) t->pending[REFRESH_US] = st->refresh_us;
    t->pending[NOMINAL_US] = st->nominal_us;
    return now;
}

HUI_VULKAN_API void hui_vulkan_trace_input(HuiVulkan *st, uint32_t kind, uint64_t time_us) {
    if (st && st->trace) trace_input(st->trace, kind, time_us);
}

// The number the recorder will give the next frame, or 0 when nothing is recorded.
HUI_VULKAN_API uint64_t hui_vulkan_trace_next(HuiVulkan *st) {
    return st && st->trace ? st->trace->frames + 1u : 0u;
}

HUI_VULKAN_API void hui_vulkan_trace_mark(HuiVulkan *st, uint32_t phase, uint64_t layout, uint64_t paint, uint64_t reuse) {
    if (st && st->trace) trace_mark(st->trace, phase, layout, paint, reuse);
}

HUI_VULKAN_API void hui_vulkan_trace_work(HuiVulkan *st, uint64_t views, uint64_t glyphs) {
    if (!st || !st->trace) return;
    st->trace->pending[VIEW_CALLS] = views;
    st->trace->pending[SHAPED_GLYPHS] = glyphs;
}

HUI_VULKAN_API void hui_vulkan_trace_detail(HuiVulkan *st, uint32_t kind) {
    if (st && st->trace) trace_detail(st->trace, kind, trace_us());
}

// How many bytes `hui_vulkan_trace_read` may need.
HUI_VULKAN_API uint64_t hui_vulkan_trace_size(HuiVulkan *st) {
    return st ? trace_size(st->trace) : 0u;
}

HUI_VULKAN_API uint32_t hui_vulkan_trace_read(HuiVulkan *st, uint8_t *out, uint64_t cap, uint32_t frozen) {
    if (!st || !st->trace) return 0u;
    for (uint32_t i = 0; st->device && i < MAX_FRAMES_IN_FLIGHT; i++) trace_finished(st, &st->slots[i]);
    return trace_dump(st->trace, out, cap, (int)frozen);
}

// Waits for the frame last drawn without a window, and copies it out.
HUI_VULKAN_API int32_t hui_vulkan_read_frame(HuiVulkan *st, uint8_t *out_rgba_ptr, uint64_t out_rgba_len) {
    if (!st || !st->device || !st->still_extent.width || !st->still[0].view) return -1;
    VkImage src_img = st->still[st->last_still_slot].image;
    VkExtent2D ext = st->still_extent;
    uint64_t byte_len = (uint64_t)ext.width * (uint64_t)ext.height * 4u;
    if (out_rgba_len < byte_len) return -2;

    MappedBuffer stage = {0};
    VkResult r = st->pfn_wait_idle(st->device);
    if (r == VK_SUCCESS) r = grow_mapped_buffer(st, &stage, byte_len);
    if (r != VK_SUCCESS) return r;

    FrameSlot *slot = &st->slots[st->frame_slot];
    VkCommandBuffer cmd = slot->cmd;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    r = st->pfn_begin_cb(cmd, &cbbi);
    if (r == VK_SUCCESS) {
        barrier_image(st, cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        VkBufferImageCopy reg = {0};
        reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        reg.imageSubresource.layerCount = 1u;
        reg.imageExtent.width = ext.width;
        reg.imageExtent.height = ext.height;
        reg.imageExtent.depth = 1u;
        st->pfn_cmd_copy_img_to_buf(cmd, src_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, stage.buffer, 1u, &reg);
        barrier_image(st, cmd, src_img, VK_IMAGE_ASPECT_COLOR_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        r = st->pfn_end_cb(cmd);
    }
    if (r == VK_SUCCESS) r = st->pfn_reset_fences(st->device, 1, &slot->retired);
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &cmd;
    if (r == VK_SUCCESS) r = st->pfn_queue_submit(st->queue, 1u, &si, slot->retired);
    if (r == VK_SUCCESS) r = st->pfn_wait_fences(st->device, 1u, &slot->retired, VK_TRUE, ~0ULL);
    if (r == VK_SUCCESS) memcpy(out_rgba_ptr, stage.mapped, (size_t)byte_len);
    destroy_mapped_buffer(st, &stage);
    if (r != VK_SUCCESS) return r;

    if (st->swap_format == VK_FORMAT_B8G8R8A8_UNORM || st->swap_format == VK_FORMAT_B8G8R8A8_SRGB) {
        for (uint64_t i = 0; i < byte_len; i += 4u) {
            uint8_t tmp = out_rgba_ptr[i];
            out_rgba_ptr[i] = out_rgba_ptr[i + 2u];
            out_rgba_ptr[i + 2u] = tmp;
        }
    }
    return 0;
}

// Waits until the next frame can be written without waiting. 1 when it was not so already.
HUI_VULKAN_API int32_t hui_vulkan_make_room(HuiVulkan *st) {
    if (!st || !st->device) return -1;
    VkFence retired = st->slots[st->frame_slot].retired;
    if (st->pfn_fence_status(st->device, retired) == VK_SUCCESS) return 0;
    VkResult r = st->pfn_wait_fences(st->device, 1, &retired, VK_TRUE, ~0ULL);
    return r == VK_SUCCESS ? 1 : r;
}

// How long the GPU took over the windowless frame the next one is written over, once: 0 when it
// was told before, is not done, or cannot be told.
HUI_VULKAN_API uint64_t hui_vulkan_drawn_ns(HuiVulkan *st) {
    if (!st || !st->device) return 0u;
    FrameSlot *slot = &st->slots[st->frame_slot];
    uint64_t ticks[2];
    if (!slot->untold || st->pfn_fence_status(st->device, slot->retired) != VK_SUCCESS) return 0u;
    slot->untold = VK_FALSE;
    if (st->pfn_query_results(st->device, slot->stamps, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return 0u;
    return (uint64_t)ticks_ns(st, ticks[0], ticks[1]);
}

// Writes the names of the device and its driver, and says how long they are.
HUI_VULKAN_API uint32_t hui_vulkan_describe(HuiVulkan *st, uint8_t *out, uint64_t cap) {
    PFN_vkGetPhysicalDeviceProperties2 pfn_props = !st || !st->phys ? NULL
        : (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(st->instance, "vkGetPhysicalDeviceProperties2");
    if (!pfn_props) return 0u;
    VkPhysicalDeviceDriverPropertiesKHR driver = {0};
    driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 props = {0};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props.pNext = st->driver_properties ? &driver : NULL;
    pfn_props(st->phys, &props);
    int n = st->driver_properties
        ? snprintf((char *)out, (size_t)cap, "%s, %s %s", props.properties.deviceName, driver.driverName, driver.driverInfo)
        : snprintf((char *)out, (size_t)cap, "%s", props.properties.deviceName);
    if (n < 0 || cap == 0u) return 0u;
    return (uint64_t)n < cap ? (uint32_t)n : (uint32_t)(cap - 1u);
}
