// Frame lifetime of linux_gpu.c on a real Vulkan driver with no display: a headless surface stands
// in for the Wayland one, and the driver's answers are replaced where a test wants a loss.
// Every call also goes through the validation layer with synchronization checks, and anything it
// reports is a failure. Needs VK_EXT_headless_surface (Mesa) and VK_LAYER_KHRONOS_validation:
//
//   cc -Wall -Wextra -Iui_host_linux/native/x86_64-unknown-linux-gnu -o out/gpu_test
//      ui_host_linux/native/gpu_test.c -ldl
//   out/gpu_test
//
// from the repository root, after ui_host_linux/native/build.sh has written the headers.

#define vkCreateInstance       test_create_instance
#define vkGetInstanceProcAddr  test_instance_proc
#define vkGetDeviceProcAddr    test_device_proc
#include "linux_gpu.c"
#undef vkCreateInstance
#undef vkGetInstanceProcAddr
#undef vkGetDeviceProcAddr

#include <dlfcn.h>
#include <stdio.h>

static int failures;
#define CHECK(cond) do { \
    if (!(cond)) { failures++; fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// ---- The driver, with faults ----

typedef enum { AT_NONE, AT_ACQUIRE, AT_SUBMIT, AT_PRESENT, AT_WAIT, AT_SUPPORT, AT_SURFACE, AT_PIPELINE } FaultPoint;
static struct { FaultPoint at; VkResult result; uint32_t times; } fault;

static VkBool32 faulted(FaultPoint at) {
    if (fault.at != at || fault.times == 0u) return VK_FALSE;
    fault.times--;
    return VK_TRUE;
}
static void inject(FaultPoint at, VkResult result, uint32_t times) {
    fault.at = at;
    fault.result = result;
    fault.times = times;
}

static PFN_vkCreateInstance real_create_instance;
static PFN_vkGetInstanceProcAddr real_instance_proc;
static PFN_vkGetDeviceProcAddr real_device_proc;
static PFN_vkAcquireNextImageKHR real_acquire;
static PFN_vkQueueSubmit real_submit;
static PFN_vkQueuePresentKHR real_present;
static PFN_vkCreateGraphicsPipelines real_create_pipes;
static PFN_vkDestroyPipeline real_destroy_pipe;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_surf_caps;
static PFN_vkCreateSwapchainKHR real_create_swapchain;
static PFN_vkGetPhysicalDeviceFormatProperties real_format_props;
static PFN_vkGetPhysicalDeviceProperties real_properties;
static PFN_vkGetPhysicalDeviceProperties2 real_properties2;
static PFN_vkGetPhysicalDeviceSurfaceFormatsKHR real_formats;
static PFN_vkGetPhysicalDeviceSurfaceSupportKHR real_support;
static PFN_vkEnumerateDeviceExtensionProperties real_extensions;
static PFN_vkCreateDevice real_create_device;
static PFN_vkDeviceWaitIdle real_wait;
static PFN_vkCreateFramebuffer real_create_frame;
static PFN_vkDestroyFramebuffer real_destroy_frame;
static struct {
    VkFormat depth_only, surface_only;
    VkBool32 hide_driver, no_rgba, no_transfer_src, lose_surface;
    uint32_t devices, pipelines, frames, live_frames, fail_frame;
} probe;
static struct {
    VkBool32 active;
    VkExtent2D min_ext;
    VkExtent2D max_ext;
    VkFlags alpha_mask;
    VkBool32 force_alpha_mask;
    VkFlags real_alpha;
    VkExtent2D last_ext;
    uint32_t last_alpha;
    VkSurfaceTransformFlagsKHR transforms;
    VkSurfaceTransformFlagBitsKHR real_transform, last_transform;
    VkPresentModeKHR last_mode;
} caps_override;
static struct { uint32_t batch, seen, missing, live; } pipes;
static uint32_t presented;
static VkDebugUtilsMessengerEXT messenger_handle;

static VkResult test_surf_caps(VkPhysicalDevice phys, VkSurfaceKHR surf, VkSurfaceCapabilitiesKHR *out) {
    VkResult r = real_surf_caps(phys, surf, out);
    if (r == VK_SUCCESS && probe.no_transfer_src) out->supportedUsageFlags &= ~VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (r == VK_SUCCESS && caps_override.active) {
        if (caps_override.transforms) {
            caps_override.real_transform = out->currentTransform;
            out->supportedTransforms = caps_override.transforms;
            out->currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
        }
        caps_override.real_alpha = out->supportedCompositeAlpha;
        if (caps_override.min_ext.width) out->minImageExtent.width = caps_override.min_ext.width;
        if (caps_override.min_ext.height) out->minImageExtent.height = caps_override.min_ext.height;
        if (caps_override.max_ext.width && caps_override.max_ext.width < out->maxImageExtent.width) {
            out->maxImageExtent.width = caps_override.max_ext.width;
        }
        if (caps_override.max_ext.height && caps_override.max_ext.height < out->maxImageExtent.height) {
            out->maxImageExtent.height = caps_override.max_ext.height;
        }
        if (caps_override.force_alpha_mask) {
            out->supportedCompositeAlpha = caps_override.alpha_mask;
        }
    }
    return r;
}

static VkResult test_create_swapchain(
    VkDevice dev, const VkSwapchainCreateInfoKHR *info, const VkAllocationCallbacks *alloc, VkSwapchainKHR *out)
{
    caps_override.last_ext = info->imageExtent;
    caps_override.last_alpha = info->compositeAlpha;
    caps_override.last_transform = info->preTransform;
    caps_override.last_mode = info->presentMode;
    // Record what was selected from synthetic caps. The validation layer and
    // real swapchain must still receive the actual platform's supported bits.
    VkSwapchainCreateInfoKHR adjusted = *info;
    if (caps_override.active && caps_override.transforms) adjusted.preTransform = caps_override.real_transform;
    if (caps_override.active && caps_override.force_alpha_mask && !(caps_override.real_alpha & info->compositeAlpha))
        adjusted.compositeAlpha = choose_composite_alpha(caps_override.real_alpha);
    return real_create_swapchain(dev, &adjusted, alloc, out);
}

static VkResult test_acquire(VkDevice d, VkSwapchainKHR s, uint64_t ns, VkSemaphore sem, VkFence f, uint32_t *i) {
    if (probe.lose_surface) {
        probe.lose_surface = VK_FALSE;
        return VK_ERROR_SURFACE_LOST_KHR;
    }
    return faulted(AT_ACQUIRE) ? fault.result : real_acquire(d, s, ns, sem, f, i);
}
static VkResult test_submit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence f) {
    return faulted(AT_SUBMIT) ? fault.result : real_submit(q, n, si, f);
}
static VkResult test_present(VkQueue q, const VkPresentInfoKHR *pi) {
    VkResult r = real_present(q, pi);
    if (faulted(AT_PRESENT)) return fault.result;
    if (r == VK_SUCCESS) presented++;
    return r;
}

// On error Vulkan can return a mixture of live pipelines and null handles, in any order.
static VkResult test_create_pipes(VkDevice d, VkPipelineCache cache, uint32_t n,
    const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *out)
{
    for (uint32_t i = 0; i < n; ++i) CHECK(infos[i].renderPass && !infos[i].pNext);
    if (faulted(AT_PIPELINE)) return fault.result;
    probe.pipelines += n;
    VkResult r = real_create_pipes(d, cache, n, infos, alloc, out);
    if (!pipes.batch) return r;
    const uint32_t expected = pipes.seen ? 3u : 4u;
    CHECK(r == VK_SUCCESS && n == expected);
    if (r != VK_SUCCESS || n != expected) return r;
    pipes.seen++;
    pipes.live += n;
    if (pipes.seen != pipes.batch) return r;
    for (uint32_t i = 0; i < n; i++) {
        if (!(pipes.missing & (1u << i))) continue;
        real_destroy_pipe(d, out[i], alloc);
        out[i] = 0;
        pipes.live--;
    }
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static void test_destroy_pipe(VkDevice d, VkPipeline pipe, const VkAllocationCallbacks *alloc) {
    if (pipes.batch && pipe) {
        CHECK(pipes.live > 0u);
        pipes.live--;
    }
    real_destroy_pipe(d, pipe, alloc);
}

static void test_properties(VkPhysicalDevice phys, VkPhysicalDeviceProperties *out) {
    real_properties(phys, out);
    if (probe.hide_driver) out->apiVersion = VK_API_VERSION_1_1;
}

static void test_properties2(VkPhysicalDevice phys, VkPhysicalDeviceProperties2 *out) {
    if (probe.hide_driver) CHECK(!out->pNext);
    real_properties2(phys, out);
}

static VkResult test_extensions(VkPhysicalDevice phys, const char *layer, uint32_t *n, VkExtensionProperties *out) {
    VkResult r = real_extensions(phys, layer, n, out);
    if (probe.hide_driver && out && r == VK_SUCCESS) {
        for (uint32_t i = 0; i < *n; ++i) {
            if (!strcmp(out[i].extensionName, VK_KHR_DRIVER_PROPERTIES_EXTENSION_NAME)) {
                out[i] = out[--*n];
                break;
            }
        }
    }
    return r;
}

static void test_format_props(VkPhysicalDevice phys, VkFormat fmt, VkFormatProperties *out) {
    real_format_props(phys, fmt, out);
    if (probe.depth_only && fmt != probe.depth_only)
        out->optimalTilingFeatures &= ~VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (probe.no_rgba && fmt == VK_FORMAT_R8G8B8A8_UNORM) out->optimalTilingFeatures = 0;
}

static VkResult test_surface_formats(VkPhysicalDevice phys, VkSurfaceKHR surface, uint32_t *n, VkSurfaceFormatKHR *out) {
    VkResult r = real_formats(phys, surface, n, out);
    if (r != VK_SUCCESS || !out || !probe.surface_only) return r;
    for (uint32_t i = 0; i < *n; ++i) {
        if (out[i].format != probe.surface_only || out[i].colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) continue;
        out[0] = out[i];
        *n = 1;
        return VK_SUCCESS;
    }
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

static VkResult test_support(VkPhysicalDevice phys, uint32_t family, VkSurfaceKHR surface, VkBool32 *fits) {
    if (faulted(AT_SUPPORT)) {
        *fits = VK_FALSE;
        return fault.result;
    }
    return real_support(phys, family, surface, fits);
}

static VkResult test_create_device(VkPhysicalDevice phys, const VkDeviceCreateInfo *info,
                                   const VkAllocationCallbacks *alloc, VkDevice *out) {
    CHECK(!info->pNext && !info->pEnabledFeatures);
    ++probe.devices;
    return real_create_device(phys, info, alloc, out);
}

static VkResult test_wait(VkDevice dev) {
    VkResult r = real_wait(dev);
    return faulted(AT_WAIT) ? fault.result : r;
}

static VkResult test_create_frame(VkDevice dev, const VkFramebufferCreateInfo *info,
                                  const VkAllocationCallbacks *alloc, VkFramebuffer *out) {
    if (++probe.frames == probe.fail_frame) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    VkResult r = real_create_frame(dev, info, alloc, out);
    if (r == VK_SUCCESS) ++probe.live_frames;
    return r;
}

static void test_destroy_frame(VkDevice dev, VkFramebuffer frame, const VkAllocationCallbacks *alloc) {
    CHECK(probe.live_frames > 0);
    --probe.live_frames;
    real_destroy_frame(dev, frame, alloc);
}

static VkBool32 on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *user) {
    (void)severity; (void)types; (void)user;
    failures++;
    fprintf(stderr, "validation: %s\n", data->pMessage);
    return VK_FALSE;
}

VkResult test_create_instance(const VkInstanceCreateInfo *wanted, const VkAllocationCallbacks *alloc, VkInstance *out) {
    CHECK(wanted->pApplicationInfo->apiVersion == VK_API_VERSION_1_1);
    const VkValidationFeatureEnableEXT sync = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    const char *layers[] = { "VK_LAYER_KHRONOS_validation" };
    const char *exts[] = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_KHR_SURFACE_EXTENSION_NAME,
        VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME };
    VkValidationFeaturesEXT features = {
        .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
        .enabledValidationFeatureCount = 1u,
        .pEnabledValidationFeatures = &sync,
    };
    VkDebugUtilsMessengerCreateInfoEXT messenger = {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, .pNext = &features,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = on_message,
    };
    VkInstanceCreateInfo ici = *wanted;
    ici.pNext = &messenger;
    ici.enabledLayerCount = 1u;
    ici.ppEnabledLayerNames = layers;
    ici.enabledExtensionCount = sizeof(exts) / sizeof(*exts);
    ici.ppEnabledExtensionNames = exts;
    VkResult r = real_create_instance(&ici, alloc, out);
    if (r != VK_SUCCESS) return r;
    PFN_vkCreateDebugUtilsMessengerEXT create = (PFN_vkCreateDebugUtilsMessengerEXT)
        real_instance_proc(*out, "vkCreateDebugUtilsMessengerEXT");
    messenger.pNext = NULL;
    return create(*out, &messenger, NULL, &messenger_handle);
}

static void test_destroy_instance(VkInstance inst, const VkAllocationCallbacks *alloc) {
    PFN_vkDestroyDebugUtilsMessengerEXT destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)
        real_instance_proc(inst, "vkDestroyDebugUtilsMessengerEXT");
    destroy(inst, messenger_handle, NULL);
    ((PFN_vkDestroyInstance)real_instance_proc(inst, "vkDestroyInstance"))(inst, alloc);
}

static VkResult create_headless(VkInstance inst, VkSurfaceKHR *out) {
    VkHeadlessSurfaceCreateInfoEXT info = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    PFN_vkCreateHeadlessSurfaceEXT create =
        (PFN_vkCreateHeadlessSurfaceEXT)real_instance_proc(inst, "vkCreateHeadlessSurfaceEXT");
    return create(inst, &info, NULL, out);
}

static VkResult test_create_surface(
    VkInstance inst, const VkWaylandSurfaceCreateInfoKHR *info, const VkAllocationCallbacks *alloc, VkSurfaceKHR *out)
{
    (void)info;
    (void)alloc;
    return create_headless(inst, out);
}

PFN_vkVoidFunction test_instance_proc(VkInstance inst, const char *name) {
    if (strcmp(name, "vkDestroyInstance") == 0) return (PFN_vkVoidFunction)test_destroy_instance;
    if (strcmp(name, "vkCreateWaylandSurfaceKHR") == 0) return (PFN_vkVoidFunction)test_create_surface;
    PFN_vkVoidFunction fn = real_instance_proc(inst, name);
    if (strcmp(name, "vkGetPhysicalDeviceProperties") == 0) {
        real_properties = (PFN_vkGetPhysicalDeviceProperties)fn;
        return (PFN_vkVoidFunction)test_properties;
    }
    if (strcmp(name, "vkGetPhysicalDeviceProperties2") == 0) {
        real_properties2 = (PFN_vkGetPhysicalDeviceProperties2)fn;
        return (PFN_vkVoidFunction)test_properties2;
    }
    if (strcmp(name, "vkGetPhysicalDeviceFormatProperties") == 0) {
        real_format_props = (PFN_vkGetPhysicalDeviceFormatProperties)fn;
        return (PFN_vkVoidFunction)test_format_props;
    }
    if (strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR") == 0) {
        real_formats = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)fn;
        return (PFN_vkVoidFunction)test_surface_formats;
    }
    if (strcmp(name, "vkGetPhysicalDeviceSurfaceSupportKHR") == 0) {
        real_support = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)fn;
        return (PFN_vkVoidFunction)test_support;
    }
    if (strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0) {
        real_extensions = (PFN_vkEnumerateDeviceExtensionProperties)fn;
        return (PFN_vkVoidFunction)test_extensions;
    }
    if (strcmp(name, "vkCreateDevice") == 0) {
        real_create_device = (PFN_vkCreateDevice)fn;
        return (PFN_vkVoidFunction)test_create_device;
    }
    if (strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
        real_surf_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)fn;
        return (PFN_vkVoidFunction)test_surf_caps;
    }
    return fn;
}

PFN_vkVoidFunction test_device_proc(VkDevice dev, const char *name) {
    CHECK(!strstr(name, "CmdBeginRendering") && !strstr(name, "CmdEndRendering") &&
        !strstr(name, "CmdWriteTimestamp2") && !strstr(name, "CmdPipelineBarrier2"));
    PFN_vkVoidFunction fn = real_device_proc(dev, name);
    if (strcmp(name, "vkDeviceWaitIdle") == 0) {
        real_wait = (PFN_vkDeviceWaitIdle)fn;
        return (PFN_vkVoidFunction)test_wait;
    }
    if (strcmp(name, "vkCreateFramebuffer") == 0) {
        real_create_frame = (PFN_vkCreateFramebuffer)fn;
        return (PFN_vkVoidFunction)test_create_frame;
    }
    if (strcmp(name, "vkDestroyFramebuffer") == 0) {
        real_destroy_frame = (PFN_vkDestroyFramebuffer)fn;
        return (PFN_vkVoidFunction)test_destroy_frame;
    }
    if (strcmp(name, "vkCreateSwapchainKHR") == 0) {
        real_create_swapchain = (PFN_vkCreateSwapchainKHR)fn;
        return (PFN_vkVoidFunction)test_create_swapchain;
    }
    if (strcmp(name, "vkCreateGraphicsPipelines") == 0) {
        real_create_pipes = (PFN_vkCreateGraphicsPipelines)fn;
        return (PFN_vkVoidFunction)test_create_pipes;
    }
    if (strcmp(name, "vkDestroyPipeline") == 0) {
        real_destroy_pipe = (PFN_vkDestroyPipeline)fn;
        return (PFN_vkVoidFunction)test_destroy_pipe;
    }
    if (strcmp(name, "vkAcquireNextImageKHR") == 0) {
        real_acquire = (PFN_vkAcquireNextImageKHR)fn;
        return (PFN_vkVoidFunction)test_acquire;
    }
    if (strcmp(name, "vkQueueSubmit") == 0) {
        real_submit = (PFN_vkQueueSubmit)fn;
        return (PFN_vkVoidFunction)test_submit;
    }
    if (strcmp(name, "vkQueuePresentKHR") == 0) {
        real_present = (PFN_vkQueuePresentKHR)fn;
        return (PFN_vkVoidFunction)test_present;
    }
    return fn;
}

// ---- Scenes ----

#define W 320u
#define H 200u
#define SCENE_MAX (4096u * INSTANCE_WORDS)

static uint32_t rng_state = 1u;
static uint32_t rnd(uint32_t below) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return (rng_state >> 8) % below;
}

static uint32_t bits(float v) {
    uint32_t b;
    memcpy(&b, &v, sizeof(b));
    return b;
}

// An opaque rectangle, laid out as `ui_core.scene` writes it.
static void rect(uint32_t *w, float x, float y, float width, float height, float r, float g, float b) {
    memset(w, 0, INSTANCE_BYTES);
    w[0] = bits(x);
    w[1] = bits(y);
    w[2] = bits(width);
    w[3] = bits(height);
    w[8] = bits(r);
    w[9] = bits(g);
    w[10] = bits(b);
    w[11] = bits(1.0f);
    w[26] = bits((float)W);
    w[27] = bits((float)H);
}

static void random_rect(uint32_t *w) {
    rect(w, (float)rnd(W), (float)rnd(H), 1.0f + (float)rnd(60), 1.0f + (float)rnd(60),
         (float)rnd(256) / 255.0f, (float)rnd(256) / 255.0f, (float)rnd(256) / 255.0f);
}

static uint32_t scene[SCENE_MAX];
static uint32_t earlier[SCENE_MAX];
static uint32_t store[1u << 20];

static HuiVulkan *open_renderer(void) {
    HuiVulkan *st = (HuiVulkan *)hling_create(1u, 1u,
        (const uint8_t *)k_uber_vert_spv, sizeof(k_uber_vert_spv),
        (const uint8_t *)k_uber_frag_spv, sizeof(k_uber_frag_spv));
    if (!st) {
        fprintf(stderr, "no Vulkan 1.1 device with a headless surface\n");
        exit(2);
    }
    hling_resize(st, W, H);
    return st;
}

static int32_t show(HuiVulkan *st, uint64_t len) {
    return hling_submit_frame(st, scene, len, (float)W, (float)H, 1.0f, 0x102030ffu);
}

static VkBool32 holds(const FrameSlot *slot, const uint32_t *words, uint64_t len) {
    return memcmp(slot->instances.mapped, words, (size_t)len * sizeof(uint32_t)) == 0;
}

// Whatever changes between frames, the buffer a frame is drawn from holds exactly its scene, and
// the one the frame before it may still be reading is left alone.
static void frames_in_flight_keep_their_scene(void) {
    HuiVulkan *st = open_renderer();
    uint64_t len = 0, before_len = 0;
    for (uint32_t frame = 0; frame < 300u; frame++) {
        memcpy(earlier, scene, sizeof(earlier));
        before_len = len;
        uint32_t op = rnd(4);
        uint64_t count = len / INSTANCE_WORDS;
        if (op == 0u || count == 0u) {
            uint64_t add = frame == 200u ? 2500u : 1u + rnd(40);
            for (uint64_t i = 0; i < add && len < SCENE_MAX; i++, len += INSTANCE_WORDS) random_rect(scene + len);
        } else if (op == 1u) {
            len -= (uint64_t)rnd((uint32_t)count) * INSTANCE_WORDS;
        } else if (op == 2u) {
            uint64_t at = (uint64_t)rnd((uint32_t)count) * INSTANCE_WORDS;
            memmove(scene + at, scene + at + INSTANCE_WORDS, (size_t)(len - at - INSTANCE_WORDS) * 4u);
            len -= INSTANCE_WORDS;
        } else {
            random_rect(scene + (uint64_t)rnd((uint32_t)count) * INSTANCE_WORDS);
        }
        uint32_t slot = st->frame_slot;
        CHECK(show(st, len) == HUI_VULKAN_SHOWN);
        CHECK(holds(&st->slots[slot], scene, len));
        if (frame > 0u) CHECK(holds(&st->slots[1u - slot], earlier, before_len));
    }
    hling_destroy(st);
}

// Work is proportional to what changed: a frame like the one before it sends nothing, and one
// changed instance is sent once to each of the two copies.
static void unchanged_instances_are_not_sent(void) {
    HuiVulkan *st = open_renderer();
    uint64_t len = 1000u * INSTANCE_WORDS;
    for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) random_rect(scene + at);
    for (uint32_t i = 0; i < 2u; i++) CHECK(show(st, len) == HUI_VULKAN_SHOWN);
    uint64_t sent = hling_uploaded_bytes(st);
    for (uint32_t i = 0; i < 4u; i++) CHECK(show(st, len) == HUI_VULKAN_SHOWN);
    CHECK(hling_uploaded_bytes(st) == sent);
    scene[500u * INSTANCE_WORDS] ^= 0x00400000u;
    for (uint32_t i = 0; i < 4u; i++) CHECK(show(st, len) == HUI_VULKAN_SHOWN);
    CHECK(hling_uploaded_bytes(st) == sent + 2u * 128u);
    hling_destroy(st);
}

// The stores only grow: what is there is not sent again, also when the buffer has to be replaced.
static void stores_send_what_was_added(void) {
    HuiVulkan *st = open_renderer();
    uint64_t total = sizeof(store) / sizeof(store[0]);
    for (uint64_t i = 0; i < total; i++) store[i] = (uint32_t)i * 2654435761u;
    uint64_t len = 0;
    while (len < total) {
        uint64_t added = 1u + rnd(1u << 16);
        if (len + added > total) added = total - len;
        VkBool32 fits = (len + added) * 4u <= st->outlines.buf.capacity;
        uint64_t sent = hling_uploaded_bytes(st);
        len += added;
        CHECK(hling_upload_outlines(st, store, len) == 0);
        if (fits) CHECK(hling_uploaded_bytes(st) - sent == added * 4u);
        CHECK(memcmp(st->outlines.buf.mapped, store, (size_t)len * 4u) == 0);
        CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_SHOWN);
    }
    hling_destroy(st);
}

static void picture(HuiVulkan *st, uint64_t len, uint8_t *out) {
    CHECK(draw_frame(st, VK_FALSE, scene, len, (float)W, (float)H, 1.0f, 0x102030ffu) == VK_SUCCESS);
    CHECK(hling_read_frame(st, out, W * H * 4u) == 0);
}

// After any loss the next frame or the one after it is shown, with everything in it.
static void losses_end_in_a_whole_frame(void) {
    static uint8_t want[W * H * 4u], got[W * H * 4u];
    static const struct { FaultPoint at; VkResult result; } losses[] = {
        { AT_ACQUIRE, VK_ERROR_OUT_OF_DATE_KHR },  { AT_PRESENT, VK_ERROR_OUT_OF_DATE_KHR },
        { AT_ACQUIRE, VK_ERROR_SURFACE_LOST_KHR }, { AT_PRESENT, VK_ERROR_SURFACE_LOST_KHR },
        { AT_ACQUIRE, VK_ERROR_DEVICE_LOST },      { AT_PRESENT, VK_ERROR_DEVICE_LOST },
        { AT_SUBMIT, VK_ERROR_DEVICE_LOST },       { AT_ACQUIRE, VK_TIMEOUT },
        { AT_PRESENT, VK_SUBOPTIMAL_KHR },
    };
    HuiVulkan *st = open_renderer();
    uint64_t len = 200u * INSTANCE_WORDS;
    for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) random_rect(scene + at);
    CHECK(show(st, len) == HUI_VULKAN_SHOWN);
    picture(st, len, want);
    uint32_t colors = 0;
    for (uint32_t i = 4u; i < sizeof(want); i += 4u) colors += memcmp(want + i, want + i - 4u, 4u) != 0;
    CHECK(colors > 100u);

    for (uint32_t i = 0; i < sizeof(losses) / sizeof(losses[0]); i++) {
        uint32_t tries = 0;
        inject(losses[i].at, losses[i].result, 1u);
        int32_t rc;
        do {
            CHECK(hling_upload_outlines(st, store, 5000u) == 0);
            CHECK(hling_upload_images(st, store + 5000u, 5000u, NULL, 0u) == 0);
            uint32_t slot = st->frame_slot;
            rc = show(st, len);
            CHECK(rc != HUI_VULKAN_SHOWN || holds(&st->slots[slot], scene, len) || tries > 0u);
        } while (rc == HUI_VULKAN_NOT_SHOWN && ++tries < 3u);
        CHECK(fault.times == 0u);
        CHECK(rc == HUI_VULKAN_SHOWN && tries <= 1u);
        CHECK(memcmp(st->outlines.buf.mapped, store, 5000u * 4u) == 0);
        CHECK(memcmp(st->images.buf.mapped, store + 5000u, 5000u * 4u) == 0);
        // Words written over go again by themselves, and those past what was sent only once.
        uint64_t sent = hling_uploaded_bytes(st);
        const uint64_t edited[] = { 10u, 12u, 4000u, 5003u };
        for (uint32_t k = 0; k < 4u; k += 2u) {
            for (uint64_t at = edited[k]; at < edited[k + 1u]; at++) store[5000u + at] ^= 0xFFu;
        }
        CHECK(hling_upload_images(st, store + 5000u, 5003u, edited, 4u) == 0);
        CHECK(memcmp(st->images.buf.mapped, store + 5000u, 5003u * 4u) == 0);
        CHECK(hling_uploaded_bytes(st) - sent == (2u + 1003u) * 4u);
        for (uint32_t k = 0; k < 3u; k++) CHECK(show(st, len) == HUI_VULKAN_SHOWN);
        picture(st, len, got);
        CHECK(memcmp(want, got, sizeof(want)) == 0);
    }

    // A device that is lost every time ends in an error, not in a loop.
    inject(AT_SUBMIT, VK_ERROR_DEVICE_LOST, 1000u);
    uint32_t tries = 0;
    int32_t rc;
    while ((rc = show(st, len)) == HUI_VULKAN_NOT_SHOWN && tries < 100u) tries++;
    CHECK(rc < 0);
    inject(AT_NONE, VK_SUCCESS, 0u);
    hling_destroy(st);
}

static HuiVulkan *open_without_window(uint32_t w, uint32_t h) {
    HuiVulkan *st = (HuiVulkan *)hling_create(0u, 0u, NULL, 0, NULL, 0);
    CHECK(st && hling_resize(st, w, h) == 0);
    return st;
}

// Without a window the last of several frames is what is read, at the size it was drawn, and it is
// what a renderer that never drew another one gives.
static void frames_without_a_window_can_be_read(void) {
    static uint8_t want[W * H * 4u], got[W * H * 4u];
    for (uint32_t round = 0; round < 6u; round++) {
        HuiVulkan *st = open_without_window(W, H);
        CHECK(hling_read_frame(st, got, sizeof(got)) < 0);
        uint32_t w = W, h = H;
        uint64_t len = 0;
        for (uint32_t i = 0; i < 12u; i++) {
            if (i % 5u == 4u) {
                w = 64u + rnd(W - 64u);
                h = 64u + rnd(H - 64u);
                CHECK(hling_resize(st, w, h) == 0);
            }
            len = (1u + rnd(200)) * INSTANCE_WORDS;
            for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) random_rect(scene + at);
            CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) == HUI_VULKAN_SHOWN);
            if (i % 4u == 3u) CHECK(hling_read_frame(st, got, sizeof(got)) == 0);
        }
        inject(AT_SUBMIT, VK_ERROR_DEVICE_LOST, 1u);
        CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) < 0);
        inject(AT_NONE, VK_SUCCESS, 0u);
        hling_destroy(st);

        st = open_without_window(w, h);
        CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) == HUI_VULKAN_SHOWN);
        CHECK(hling_read_frame(st, want, sizeof(want)) == 0);
        hling_destroy(st);
        CHECK(memcmp(want, got, (size_t)w * h * 4u) == 0);
    }
}

// A layer ends before this batch, so gl_InstanceIndex starts at 2. The blue
// alpha pass must cover red but fail depth wherever the later green quad drew.
static void clipped_batch_keeps_painter_order(void) {
    HuiVulkan *st = open_without_window(32, 24);
    uint32_t rows[5][INSTANCE_WORDS];
    rect(rows[0], 0, 0, 32, 24, 0, 0, 0);
    rows[0][17] = KIND_LAYER;
    rows[0][18] = bits(1.0f);
    rect(rows[1], 0, 0, 32, 24, 0, 0, 0);
    rows[1][17] = KIND_LAYER_END;
    rect(rows[2], 0, 0, 32, 24, 1, 0, 0);
    rows[2][30] = FLAG_OPAQUE;
    rect(rows[3], 4, 3, 24, 18, 0, 0, 1);
    rect(rows[4], 0, 0, 32, 24, 0, 1, 0);
    rows[4][24] = bits(9.5f);
    rows[4][25] = bits(8.5f);
    rows[4][26] = bits(20.5f);
    rows[4][27] = bits(15.5f);
    rows[4][30] = FLAG_OPAQUE;
    uint8_t rgba[24][32][4];
    if (probe.depth_only) CHECK(st->depth_format == probe.depth_only);
    if (probe.no_rgba) CHECK(st->swap_format == VK_FORMAT_B8G8R8A8_UNORM);
    uint8_t description[512];
    CHECK(hling_describe(st, description, sizeof(description)) > 0);
    uint32_t original[5][INSTANCE_WORDS];
    memcpy(original, rows, sizeof(rows));
    uint64_t before = hling_uploaded_bytes(st);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(hling_submit_frame(st, rows[0], 5 * INSTANCE_WORDS, 32, 24, 1, 0xff) == HUI_VULKAN_SHOWN);
    CHECK(hling_uploaded_bytes(st) - before == MAX_FRAMES_IN_FLIGHT * sizeof(rows));
    CHECK(!memcmp(original, rows, sizeof(rows)));
    CHECK(hling_read_frame(st, rgba[0][0], sizeof(rgba)) == 0);
    for (unsigned y = 0; y < 24; ++y) {
        for (unsigned x = 0; x < 32; ++x) {
            unsigned channel = 0;
            if (x >= 4 && x < 28 && y >= 3 && y < 21) channel = 2;
            if (x >= 9 && x <= 20 && y >= 8 && y <= 15) channel = 1;
            for (unsigned i = 0; i < 4; ++i)
                CHECK(rgba[y][x][i] == (i == channel || i == 3 ? 255 : 0));
        }
    }
    hling_destroy(st);
}

static void a_card_field_moves_with_its_space(void) {
    HuiVulkan *st = open_without_window(64, 48);
    uint32_t rows[3][INSTANCE_WORDS];
    uint8_t plain[48][64][4], shifted[48][64][4];
    rect(rows[0], 5, 6, 0, 0, 0, 0, 0);
    rows[0][17] = 15; // KIND_SPACE
    rows[0][24] = bits(8);
    rows[0][25] = bits(9);
    rows[0][26] = bits(55);
    rows[0][27] = bits(43);
    rect(rows[1], 0, 0, 64, 48, 1, 1, 1);
    rows[1][6] = bits(1);
    rows[1][17] = 12; // KIND_CARD_FIELD
    rows[1][22] = bits(0.625f);
    rows[1][28] = 0xfffffff0u;
    rows[1][29] = 0x7ffffff0u;
    rect(rows[2], 0, 0, 0, 0, 1, 0, 0);
    rows[2][4] = rows[2][5] = bits(16.5f);
    rows[2][6] = bits(0.25f);
    rows[2][7] = bits(3);
    rows[2][12] = bits(1);
    rows[2][13] = bits(0.75f);
    rows[2][17] = 13; // KIND_FIELD_DATA

    // Independent one-pixel-cell oracle at the wrapping seam, microCard(16, 16, ticks)
    // in ui_host_web/scene-cases.mjs. A red wave reaches only that cell in the second frame.
    const uint32_t ticks[] = {7, 0x80000007u, 0xfffffff1u};
    const uint8_t seam[][3] = {{42, 54, 86}, {31, 36, 54}, {32, 37, 56}};
    for (unsigned i = 0; i < 3; i++) {
        rows[1][19] = rows[1][31] = 0;
        rows[1][20] = bits((float)(ticks[i] >> 12));
        rows[1][21] = bits((float)(ticks[i] & 4095));
        CHECK(hling_submit_frame(st, rows[1], INSTANCE_WORDS, 64, 48, 1, 0xff) == HUI_VULKAN_SHOWN);
        CHECK(hling_read_frame(st, plain[0][0], sizeof(plain)) == 0);
        for (unsigned c = 0; c < 3; c++) CHECK(abs(plain[16][16][c] - seam[i][c]) <= 1);
        rows[1][19] = rows[1][31] = 1;
        CHECK(hling_submit_frame(st, rows[0], 3 * INSTANCE_WORDS, 64, 48, 1, 0xff) == HUI_VULKAN_SHOWN);
        CHECK(hling_read_frame(st, shifted[0][0], sizeof(shifted)) == 0);
        const uint8_t black[4] = {0, 0, 0, 255};
        for (unsigned y = 0; y < 48; y++) for (unsigned x = 0; x < 64; x++) {
            if (x == 21 && y == 22) {
                CHECK(shifted[y][x][0] > plain[16][16][0] + 1);
                continue;
            }
            const uint8_t *want = x >= 8 && x < 55 && y >= 9 && y < 43 ? plain[y - 6][x - 5] : black;
            for (unsigned c = 0; c < 4; c++) CHECK(abs(shifted[y][x][c] - want[c]) <= 1);
        }
    }
    hling_destroy(st);
}

static void cropped_blur_and_layer_keep_pixel_coordinates(void) {
    HuiVulkan *st = open_without_window(W, H);
    uint32_t rows[6][INSTANCE_WORDS];
    rect(rows[0], 0, 0, W, H, 0, 0, 0);
    rect(rows[1], 0, 0, 160, 100, 1, 1, 1);
    rect(rows[2], 151, 93, 19, 17, 0, 0, 0);
    rows[2][17] = KIND_BACKDROP_BLUR;
    rows[2][18] = bits(2.0f);
    rect(rows[3], 0, 0, W, H, 0, 0, 0);
    rows[3][17] = KIND_LAYER;
    rows[3][18] = bits(0.4f);
    rect(rows[4], 245, 23, 13, 6, 0, 1, 0);
    rect(rows[5], 0, 0, W, H, 0, 0, 0);
    rows[5][17] = KIND_LAYER_END;

    static uint8_t rgba[H][W][4];
    uint32_t frames = probe.frames;
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(hling_submit_frame(st, rows[0], 6 * INSTANCE_WORDS, W, H, 1, 0xff) == HUI_VULKAN_SHOWN);
        CHECK(hling_read_frame(st, rgba[0][0], sizeof(rgba)) == 0);
        // Two root frames, two cropped source frames, one horizontal
        // frame, and two layer frames. Subsequent submissions reuse all.
        CHECK(probe.frames == frames + 7);
        // The 5x5 box covers 9 white texels at the inside corner and 4 just outside.
        CHECK(rgba[99][159][0] == 92 && rgba[100][160][0] == 41);
        CHECK(rgba[92][159][0] == 255 && rgba[92][160][0] == 0);
        CHECK(rgba[25][250][1] == 102 && rgba[H - 26][250][1] == 0);
    }
    hling_destroy(st);
}

// Layers and blurs draw into targets both frames in flight share, and a resize replaces them.
static void effects_survive_resizing(void) {
    HuiVulkan *st = open_renderer();
    uint64_t len = 0;
    for (uint32_t i = 0; i < 6u; i++, len += INSTANCE_WORDS) random_rect(scene + len);
    static const uint32_t kinds[] = { KIND_BACKDROP_BLUR, KIND_LAYER, 0u, KIND_LAYER, 0u, KIND_BACKDROP_BLUR,
                                      KIND_LAYER_END, 0u, KIND_LAYER_END, 0u };
    for (uint32_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++, len += INSTANCE_WORDS) {
        random_rect(scene + len);
        scene[len + 17u] = kinds[i];
        if (kinds[i]) scene[len + 18u] = bits(kinds[i] == KIND_LAYER ? 0.5f : 6.0f);
    }
    uint32_t before = presented;
    for (uint32_t i = 0; i < 40u; i++) {
        if (i % 7u == 6u) CHECK(hling_resize(st, 64u + rnd(400), 64u + rnd(300)) == 0);
        CHECK(show(st, len) == HUI_VULKAN_SHOWN);
    }
    CHECK(presented - before == 40u);
    hling_destroy(st);
}

// Every frame has a row with its own input and times in the order they happened, whatever became of
// it, and word of its display is put with it however late.
static void recorded_frames_keep_their_times(void) {
    static const struct { FaultPoint at; VkResult result; } losses[] = {
        { AT_ACQUIRE, VK_TIMEOUT },                { AT_PRESENT, VK_ERROR_OUT_OF_DATE_KHR },
        { AT_ACQUIRE, VK_ERROR_SURFACE_LOST_KHR }, { AT_SUBMIT, VK_ERROR_DEVICE_LOST },
        { AT_PRESENT, VK_ERROR_DEVICE_LOST },
    };
    HuiVulkan *st = open_renderer();
    for (uint64_t at = 0; at < 50u * INSTANCE_WORDS; at += INSTANCE_WORDS) random_rect(scene + at);
    uint32_t frames = 60u, committed = 0;
    int32_t shown[60];
    for (uint32_t i = 0; i < frames; i++) {
        // A press and its release, one millisecond old, and every third time a clock of its own.
        uint32_t when = i % 3u ? (uint32_t)(trace_us() / 1000u) - 1u : 5u;
        uint32_t events[16] = { [0] = 2u, [6] = when, [8] = 3u, [14] = when };
        hling_trace_begin(st, events, 16u, 2u, 1u);
        for (uint32_t phase = DISPATCH_US; phase <= PAINT_US; phase++) hling_trace_mark(st, phase, 1u, 1u, 1u);
        CHECK(hling_trace_next(st) == i + 1u);
        inject(losses[i / 4u % 5u].at, losses[i / 4u % 5u].result, i % 4u == 3u);
        shown[i] = show(st, 50u * INSTANCE_WORDS);
        CHECK(shown[i] >= 0);
        CHECK(atomic_load(&st->trace->in_flight) <= MAX_FRAMES_IN_FLIGHT);
        // Every display is heard of two frames late.
        if (i >= 2u && shown[i - 2u] == HUI_VULKAN_SHOWN) {
            uint64_t heard[5] = { i - 1u, trace_us(), trace_us(), 16000u, 16666u };
            hling_trace_shown(st, heard, 5u, 1u);
        }
    }
    inject(AT_NONE, VK_SUCCESS, 0u);
    CHECK(st->pfn_wait_idle(st->device) == VK_SUCCESS);
    uint32_t none[8] = { 0 };
    hling_trace_begin(st, none, 8u, 0u, 1u);
    CHECK(atomic_load(&st->trace->in_flight) == 0u);
    uint64_t now = trace_us();
    for (uint32_t i = 0; i < frames; i++) {
        uint64_t row[TRACE_FIELDS];
        memcpy(row, st->trace->slots[i].row, sizeof(row));
        trace_resolve(&st->trace->slots[i], row);
        CHECK(row[SEQ] == i + 1u && row[INPUT_COUNT] == 2u && row[INPUT_MASK] == 12u && row[LAST_INPUT] == 2u * (i + 1u));
        CHECK(i % 3u ? row[INPUT_US] && row[INPUT_US] <= row[POLL_US] : !row[INPUT_US]);
        for (uint32_t phase = DISPATCH_US; phase <= PAINT_US; phase++) CHECK(row[phase - 1u] <= row[phase]);
        if (shown[i] == HUI_VULKAN_SHOWN) CHECK(row[COMMIT_US]);
        if (!row[COMMIT_US]) continue;
        CHECK(row[PAINT_US] <= row[ACQUIRE_START_US] && row[ACQUIRE_START_US] <= row[DRAWABLE_US] && row[DRAWABLE_US] <= row[COMMIT_US]);
        CHECK(row[COMMIT_US] <= now);
        if (st->pfn_calibrate && shown[i] == HUI_VULKAN_SHOWN) {
            committed++;
            CHECK(row[COMMIT_US] <= row[GPU_START_US] + 50u && row[GPU_START_US] <= row[GPU_END_US] && row[GPU_END_US] <= now + 50u);
        }
        if (shown[i] == HUI_VULKAN_SHOWN && i + 2u < frames) CHECK(row[DISPLAY_US] > row[COMMIT_US] && row[PRESENT_RESULT] == PRESENT_TIMED);
    }
    CHECK(!st->pfn_calibrate || committed > 30u);
    hling_destroy(st);
}

static void partial_pipeline_batches_are_released(void) {
    for (pipes.batch = 1u; pipes.batch <= 2u; pipes.batch++) {
        const uint32_t count = pipes.batch == 1u ? 4u : 3u;
        for (pipes.missing = 1u; pipes.missing < (1u << count); pipes.missing++) {
            pipes.seen = pipes.live = 0;
            void *gpu = hling_create(0u, 0u, NULL, 0, NULL, 0);
            CHECK(!gpu);
            hling_destroy(gpu);
            CHECK(pipes.seen == pipes.batch);
            CHECK(pipes.live == 0u);
        }
    }
    pipes.batch = 0;
}

static void swapchain_respects_surface_capabilities(void) {
    HuiVulkan *st = open_renderer();
    VkSurfaceCapabilitiesKHR real_caps = {0};
    CHECK(real_surf_caps(st->phys, st->surface, &real_caps) == VK_SUCCESS);

    // Driver limit: requesting wider than maxImageExtent clamps instead of violating VUID.
    hling_resize(st, real_caps.maxImageExtent.width + 1024u, H);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    CHECK(caps_override.last_ext.width == real_caps.maxImageExtent.width);
    CHECK(caps_override.last_ext.height == H);

    // Synthetic min/max extent and non-opaque composite alpha.
    caps_override.active = VK_TRUE;
    caps_override.min_ext = (VkExtent2D){ 64u, 48u };
    caps_override.max_ext = (VkExtent2D){ 256u, 128u };
    caps_override.force_alpha_mask = VK_TRUE;
    caps_override.alpha_mask = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
    caps_override.transforms = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;

    hling_resize(st, 512u, 400u);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    CHECK(caps_override.last_ext.width == 256u && caps_override.last_ext.height == 128u);
    CHECK(caps_override.last_alpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);

    CHECK(caps_override.last_transform == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    caps_override.alpha_mask = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    caps_override.transforms = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    hling_resize(st, 16u, 12u);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    CHECK(caps_override.last_ext.width == 64u && caps_override.last_ext.height == 48u);
    CHECK(caps_override.last_alpha == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);
    CHECK(caps_override.last_transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR);

    memset(&caps_override, 0, sizeof(caps_override));
    hling_destroy(st);
}

typedef struct { uint32_t calls; VkBool32 alive; } TestWindow;

static VkResult create_window(VkInstance inst, void *display, void *window, VkSurfaceKHR *out) {
    TestWindow *target = window;
    CHECK(display == &probe && target && target->alive);
    if (!target || !target->alive) return VK_ERROR_SURFACE_LOST_KHR;
    ++target->calls;
    if (faulted(AT_SURFACE)) return fault.result;
    return create_headless(inst, out);
}

static HuiVulkanSurface headless_window(TestWindow *window) {
    return (HuiVulkanSurface){
        .extension = VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME,
        .display = &probe, .window = window, .create = create_window,
    };
}

static void window_replacement_keeps_the_device_and_uploads(void) {
    TestWindow first = {0, VK_TRUE}, next = {0, VK_TRUE};
    probe.surface_only = VK_FORMAT_R8G8B8A8_UNORM;
    HuiVulkan *st = hui_vulkan_create(headless_window(&first), NULL, 0, NULL, 0);
    CHECK(st && first.calls == 1);
    if (!st) return;
    CHECK(hui_vulkan_resize(st, W, H) == 0);
    rect(scene, 0, 0, W, H, 1, 0, 0);
    scene[30] = FLAG_OPAQUE;
    const uint32_t words[] = {7, 11, 13, 17};
    CHECK(hui_vulkan_upload_outlines(st, words, 4) == 0);
    CHECK(hui_vulkan_upload_images(st, words, 4, NULL, 0) == 0);
    for (unsigned i = 0; i < MAX_FRAMES_IN_FLIGHT; ++i) CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_SHOWN);
    CHECK(st->swap_format == VK_FORMAT_R8G8B8A8_UNORM && !st->copy_present);
    CHECK(caps_override.last_mode == VK_PRESENT_MODE_FIFO_KHR);
    uint64_t bytes = hui_vulkan_uploaded_bytes(st);
    uint32_t devices = probe.devices, pipelines = probe.pipelines;
    CHECK(hui_vulkan_attach(st, headless_window(&next)) < 0 && !next.calls);

    hui_vulkan_detach(st);
    first.alive = VK_FALSE;
    hui_vulkan_detach(st);
    CHECK(!st->platform.create && !st->platform.window && !st->platform.display && !st->surface);
    CHECK(!st->swapchain && !probe.live_frames && st->device);
    for (unsigned i = 0; i <= MAX_LOSSES; ++i) CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_NOT_SHOWN);
    CHECK(!st->losses && first.calls == 1 && probe.devices == devices);
    HuiVulkanSurface rejected = headless_window(&next);
    rejected.extension = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
    CHECK(hui_vulkan_attach(st, rejected) < 0 && !next.calls);
    inject(AT_SURFACE, VK_ERROR_SURFACE_LOST_KHR, 1);
    CHECK(hui_vulkan_attach(st, headless_window(&next)) < 0 && next.calls == 1);
    CHECK(!st->platform.create && show(st, INSTANCE_WORDS) == HUI_VULKAN_NOT_SHOWN);
    CHECK(hui_vulkan_attach(st, headless_window(&next)) == HUI_VULKAN_RETAINED);
    CHECK(next.calls == 2 && probe.devices == devices && probe.pipelines == pipelines);
    CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_SHOWN);
    CHECK(hui_vulkan_uploaded_bytes(st) == bytes);

    // Rebuild only the format-dependent passes and pipelines. sRGB-only and
    // unreadable swapchains both use an unmodified UNORM-to-surface copy.
    const VkFormat formats[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB,
        VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM };
    for (uint32_t i = 0; i < 4; ++i) {
        hui_vulkan_detach(st);
        probe.surface_only = formats[i];
        probe.no_transfer_src = i == 3;
        CHECK(hui_vulkan_attach(st, headless_window(&next)) == HUI_VULKAN_RETAINED);
        CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_SHOWN);
        CHECK(st->surface_format == formats[i] && st->copy_present == (i != 0));
        CHECK(st->swap_format == (i < 2 ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM));
        if (i == 0 || i == 2) pipelines += 7;
        CHECK(probe.pipelines == pipelines && probe.devices == devices);
        CHECK(hui_vulkan_uploaded_bytes(st) == bytes);
    }
    probe.surface_only = VK_FORMAT_UNDEFINED;
    probe.no_transfer_src = VK_FALSE;
    CHECK(!memcmp(st->outlines.buf.mapped, words, sizeof(words)));
    CHECK(!memcmp(st->images.buf.mapped, words, sizeof(words)));

    // Loss during detach cannot open a device against the retiring window.
    uint32_t calls = next.calls;
    inject(AT_WAIT, VK_ERROR_DEVICE_LOST, 1);
    hui_vulkan_detach(st);
    CHECK(!st->device && !fault.times && !probe.live_frames);
    CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_NOT_SHOWN);
    CHECK(probe.devices == devices && !st->losses && next.calls == calls);
    CHECK(hui_vulkan_attach(st, headless_window(&next)) == HUI_VULKAN_REUPLOAD);
    CHECK(probe.devices == devices + 1 && !st->outlines.held && !st->images.held);
    CHECK(hui_vulkan_upload_outlines(st, words, 4) == 0);
    CHECK(hui_vulkan_upload_images(st, words, 4, NULL, 0) == 0);
    CHECK(show(st, INSTANCE_WORDS) == HUI_VULKAN_SHOWN);
    CHECK(hui_vulkan_uploaded_bytes(st) == bytes + 2 * sizeof(words) + INSTANCE_BYTES);
    hui_vulkan_detach(st);
    inject(AT_SUPPORT, VK_SUCCESS, 1); // old queue cannot present
    CHECK(hui_vulkan_attach(st, headless_window(&next)) == HUI_VULKAN_REUPLOAD);
    CHECK(probe.devices == devices + 2 && !fault.times);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN && first.calls == 1);
    probe.surface_only = st->swap_format == VK_FORMAT_B8G8R8A8_UNORM
        ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
    hui_vulkan_detach(st);
    inject(AT_PIPELINE, VK_ERROR_OUT_OF_DEVICE_MEMORY, 1);
    CHECK(hui_vulkan_attach(st, headless_window(&next)) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(!st->platform.create && !st->clear_pass && st->device && !fault.times);
    inject(AT_PIPELINE, VK_ERROR_DEVICE_LOST, 1);
    CHECK(hui_vulkan_attach(st, headless_window(&next)) == HUI_VULKAN_REUPLOAD);
    CHECK(probe.devices == devices + 3 && !fault.times);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    probe.surface_only = VK_FORMAT_UNDEFINED;
    hui_vulkan_destroy(st);
    CHECK(!probe.live_frames);
}

static void failed_surface_rebind_stays_detached(void) {
    TestWindow windows[3] = { {0, VK_TRUE}, {0, VK_TRUE}, {0, VK_TRUE} };
    probe.surface_only = VK_FORMAT_R8G8B8A8_UNORM;
    HuiVulkan *st = hui_vulkan_create(headless_window(&windows[0]), NULL, 0, NULL, 0);
    CHECK(st);
    if (!st) return;
    CHECK(hui_vulkan_resize(st, W, H) == 0);
    CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    uint32_t devices = probe.devices;
    for (uint32_t i = 0; i < 2; ++i) {
        // The acquired surface goes away. Fail either its replacement's
        // callback or the pipeline rebuild for a new attachment format.
        probe.lose_surface = VK_TRUE;
        if (i) probe.surface_only = VK_FORMAT_B8G8R8A8_UNORM;
        VkResult error = i ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_ERROR_SURFACE_LOST_KHR;
        inject(i ? AT_PIPELINE : AT_SURFACE, error, 1);
        CHECK(show(st, 0) == error && !probe.lose_surface && !fault.times);
        CHECK(!st->platform.create && !st->platform.window && !st->platform.display);
        CHECK(!st->surface && !st->swapchain && !probe.live_frames);
        CHECK(!i || !st->clear_pass);
        windows[i].alive = VK_FALSE;
        uint32_t calls = windows[i].calls, losses = st->losses;
        CHECK(show(st, 0) == HUI_VULKAN_NOT_SHOWN);
        CHECK(!st->still_extent.width && !probe.live_frames);
        CHECK(st->losses == losses && windows[i].calls == calls);
        CHECK(hui_vulkan_attach(st, headless_window(&windows[i + 1])) == HUI_VULKAN_RETAINED);
        CHECK(st->clear_pass && st->pipe_post_restore && probe.devices == devices);
        CHECK(show(st, 0) == HUI_VULKAN_SHOWN);
    }
    probe.surface_only = VK_FORMAT_UNDEFINED;
    hui_vulkan_destroy(st);
}

static void capability_fallbacks_preserve_pixels(void) {
    probe.hide_driver = VK_TRUE;
    probe.no_rgba = VK_TRUE;
    probe.depth_only = VK_FORMAT_D24_UNORM_S8_UINT;
    clipped_batch_keeps_painter_order();
    probe.no_rgba = VK_FALSE;
    probe.depth_only = VK_FORMAT_D16_UNORM;
    clipped_batch_keeps_painter_order();
    cropped_blur_and_layer_keep_pixel_coordinates();
    probe.depth_only = VK_FORMAT_R8_UNORM; // no usable depth attachment
    CHECK(!hling_create(0, 0, NULL, 0, NULL, 0));
    probe.depth_only = VK_FORMAT_UNDEFINED;
    probe.hide_driver = VK_FALSE;
}

static struct {
    PFN_vkCmdPushConstants push;
    PFN_vkCmdBindPipeline bind;
    VkPipeline bound, blend;
    VkPipelineLayout layout;
    uint32_t count, words[5][24];
} layer_push;

static void observe_layer_pipeline(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipeline pipe) {
    layer_push.bound = pipe;
    layer_push.bind(cmd, point, pipe);
}

static void observe_layer_push(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages,
                               uint32_t offset, uint32_t size, const void *bytes) {
    if (layout == layer_push.layout) {
        CHECK(stages == VK_SHADER_STAGE_FRAGMENT_BIT && layer_push.bound == layer_push.blend);
        CHECK(offset == 0 && size == 96 && layer_push.count < 5);
        if (layer_push.count < 5 && size == 96) memcpy(layer_push.words[layer_push.count], bytes, size);
        ++layer_push.count;
    }
    layer_push.push(cmd, layout, stages, offset, size, bytes);
}

static void layer_composites_use_the_matching_begin_and_end(void) {
    HuiVulkan *st = open_without_window(64, 48);
    layer_push.push = st->pfn_cmd_push;
    layer_push.bind = st->pfn_cmd_bind_pipe;
    layer_push.blend = st->pipe_post_blend;
    layer_push.layout = st->post_pl;
    st->pfn_cmd_push = observe_layer_push;
    st->pfn_cmd_bind_pipe = observe_layer_pipeline;
    uint32_t rows[10][INSTANCE_WORDS] = {0};
    for (uint32_t i = 0; i < 4; ++i) {
        rows[i][17] = KIND_LAYER;
        rows[i][18] = bits(0.125f * (i + 1));
        uint32_t *end = rows[4 + i];
        rect(end, 2 + i, 3, 27, 19, 0, 0, 0);
        end[14] = bits(0.25f);
        end[15] = bits(0.75f);
        end[17] = KIND_LAYER_END;
        end[18] = bits(0.875f);
        end[20] = bits(-0.25f);
        end[21] = bits(0.5f);
        end[22] = bits(1.25f);
        end[23] = bits(0.375f);
        end[28] = i + 1;
        end[29] = i + 11;
    }
    rows[8][17] = KIND_LAYER;
    rows[8][18] = bits(0.625f);
    rows[9][17] = KIND_LAYER_END;
    CHECK(hui_vulkan_submit_frame(st, rows[0], 10 * INSTANCE_WORDS, 32, 24, 2, 0xff) == HUI_VULKAN_SHOWN);
    CHECK(layer_push.count == 5);
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t *got = layer_push.words[i], *end = rows[4 + i];
        CHECK(got[2] == bits(64) && got[3] == bits(48));
        CHECK(!memcmp(got + 4, end, 16) && !memcmp(got + 8, end + 20, 16));
        CHECK(got[12] == end[14] && got[13] == end[15] && got[14] == bits(2));
        CHECK(got[15] == rows[3 - i][18] && got[16] == 5);
        CHECK(got[18] == i + 1 && got[19] == i + 11);
    }
    CHECK(layer_push.words[4][15] == bits(0.625f) && layer_push.words[4][16] == 2);
    hui_vulkan_destroy(st);
}

static void failed_framebuffers_are_released(void) {
    uint32_t rows[2][INSTANCE_WORDS] = {0};
    rows[0][17] = KIND_LAYER;
    rows[0][18] = bits(1);
    rows[1][17] = KIND_LAYER_END;
    for (uint32_t i = 1; i <= 4; ++i) {
        HuiVulkan *st = open_without_window(32, 24);
        TestWindow unused = {0, VK_TRUE};
        hui_vulkan_detach(st);
        CHECK(hui_vulkan_attach(st, headless_window(&unused)) < 0 && !unused.calls);
        probe.fail_frame = probe.frames + i;
        CHECK(hling_submit_frame(st, rows[0], 2 * INSTANCE_WORDS, 32, 24, 1, 0xff) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
        CHECK(probe.frames == probe.fail_frame);
        probe.fail_frame = 0;
        hling_destroy(st);
        CHECK(!probe.live_frames);
    }
    HuiVulkan *st = open_renderer();
    probe.fail_frame = probe.frames + 2;
    CHECK(show(st, 0) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(probe.frames == probe.fail_frame && !probe.live_frames);
    probe.fail_frame = 0;
    hling_destroy(st);
}

int main(void) {
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "%s\n", dlerror());
        return 2;
    }
    *(void **)&real_create_instance = dlsym(lib, "vkCreateInstance");
    *(void **)&real_instance_proc = dlsym(lib, "vkGetInstanceProcAddr");
    *(void **)&real_device_proc = dlsym(lib, "vkGetDeviceProcAddr");
    partial_pipeline_batches_are_released();
    swapchain_respects_surface_capabilities();
    window_replacement_keeps_the_device_and_uploads();
    failed_surface_rebind_stays_detached();
    capability_fallbacks_preserve_pixels();
    failed_framebuffers_are_released();
    layer_composites_use_the_matching_begin_and_end();
    frames_in_flight_keep_their_scene();
    unchanged_instances_are_not_sent();
    stores_send_what_was_added();
    losses_end_in_a_whole_frame();
    frames_without_a_window_can_be_read();
    clipped_batch_keeps_painter_order();
    a_card_field_moves_with_its_space();
    cropped_blur_and_layer_keep_pixel_coordinates();
    effects_survive_resizing();
    recorded_frames_keep_their_times();
    CHECK(probe.live_frames == 0);
    printf(failures ? "%d failures\n" : "gpu_test: ok\n", failures);
    return failures ? 1 : 0;
}
