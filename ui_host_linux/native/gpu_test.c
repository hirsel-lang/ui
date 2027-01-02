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

typedef enum { AT_NONE, AT_ACQUIRE, AT_SUBMIT, AT_PRESENT } FaultPoint;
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

static VkResult (*real_create_instance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
static PFN_vkVoidFunction (*real_instance_proc)(VkInstance, const char *);
static PFN_vkVoidFunction (*real_device_proc)(VkDevice, const char *);
static PFN_vkAcquireNextImageKHR real_acquire;
static PFN_vkQueueSubmit real_submit;
static PFN_vkQueuePresentKHR real_present;
static PFN_vkCreateGraphicsPipelines real_create_pipes;
static PFN_vkDestroyPipeline real_destroy_pipe;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR real_surf_caps;
static PFN_vkCreateSwapchainKHR real_create_swapchain;
static struct {
    VkBool32 active;
    VkExtent2D min_ext;
    VkExtent2D max_ext;
    VkFlags alpha_mask;
    VkBool32 force_alpha_mask;
    VkFlags real_alpha;
    VkExtent2D last_ext;
    uint32_t last_alpha;
} caps_override;
static struct { uint32_t batch, seen, missing, live; } pipes;
static uint32_t presented;
static uint64_t messenger_handle;

static VkResult test_surf_caps(VkPhysicalDevice phys, VkSurfaceKHR surf, VkSurfaceCapabilitiesKHR *out) {
    VkResult r = real_surf_caps(phys, surf, out);
    if (r == VK_SUCCESS && caps_override.active) {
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
    VkDevice dev, const VkSwapchainCreateInfoKHR *info, const void *alloc, VkSwapchainKHR *out)
{
    caps_override.last_ext = info->imageExtent;
    caps_override.last_alpha = info->compositeAlpha;
    if (caps_override.active && caps_override.force_alpha_mask &&
        !(caps_override.real_alpha & info->compositeAlpha)) {
        VkSwapchainCreateInfoKHR adjusted = *info;
        adjusted.compositeAlpha = choose_composite_alpha(caps_override.real_alpha);
        return real_create_swapchain(dev, &adjusted, alloc, out);
    }
    return real_create_swapchain(dev, info, alloc, out);
}

static VkResult test_acquire(VkDevice d, VkSwapchainKHR s, uint64_t ns, VkSemaphore sem, VkFence f, uint32_t *i) {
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
    const VkGraphicsPipelineCreateInfo *infos, const void *alloc, VkPipeline *out)
{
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

static void test_destroy_pipe(VkDevice d, VkPipeline pipe, const void *alloc) {
    if (pipes.batch && pipe) {
        CHECK(pipes.live > 0u);
        pipes.live--;
    }
    real_destroy_pipe(d, pipe, alloc);
}

typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags, severity, types;
    VkBool32 (*callback)(uint32_t, VkFlags, const void *, void *);
    void *user;
} MessengerInfo;
typedef struct {
    uint32_t sType;
    const void *pNext;
    uint32_t enabled_count;
    const uint32_t *enabled;
    uint32_t disabled_count;
    const uint32_t *disabled;
} ValidationFeatures;
typedef struct {
    uint32_t sType;
    const void *pNext;
    VkFlags flags;
    const char *id;
    int32_t number;
    const char *message;
} MessageData; // the head of VkDebugUtilsMessengerCallbackDataEXT

static VkBool32 on_message(uint32_t severity, VkFlags types, const void *data, void *user) {
    (void)severity; (void)types; (void)user;
    failures++;
    fprintf(stderr, "validation: %s\n", ((const MessageData *)data)->message);
    return VK_FALSE;
}

VkResult test_create_instance(const VkInstanceCreateInfo *wanted, const void *alloc, VkInstance *out) {
    static const uint32_t sync_validation = 4u;
    static const char *layers[1] = { "VK_LAYER_KHRONOS_validation" };
    static const char *exts[3] = { "VK_EXT_debug_utils", "VK_KHR_surface", "VK_EXT_headless_surface" };
    ValidationFeatures features = { 1000247000u, NULL, 1u, &sync_validation, 0u, NULL };
    // Warnings and errors, from validation.
    MessengerInfo messenger = { 1000128004u, &features, 0u, 0x1100u, 0x2u, on_message, NULL };
    VkInstanceCreateInfo ici = *wanted;
    ici.pNext = &messenger;
    ici.enabledLayerCount = 1u;
    ici.ppEnabledLayerNames = layers;
    ici.enabledExtensionCount = 3u;
    ici.ppEnabledExtensionNames = exts;
    VkResult r = real_create_instance(&ici, alloc, out);
    if (r != VK_SUCCESS) return r;
    VkResult (*create_messenger)(VkInstance, const MessengerInfo *, const void *, uint64_t *) =
        (VkResult (*)(VkInstance, const MessengerInfo *, const void *, uint64_t *))
            real_instance_proc(*out, "vkCreateDebugUtilsMessengerEXT");
    messenger.pNext = NULL;
    return create_messenger(*out, &messenger, NULL, &messenger_handle);
}

static void test_destroy_instance(VkInstance inst, const void *alloc) {
    void (*destroy_messenger)(VkInstance, uint64_t, const void *) =
        (void (*)(VkInstance, uint64_t, const void *))real_instance_proc(inst, "vkDestroyDebugUtilsMessengerEXT");
    destroy_messenger(inst, messenger_handle, NULL);
    ((void (*)(VkInstance, const void *))real_instance_proc(inst, "vkDestroyInstance"))(inst, alloc);
}

static VkResult test_create_surface(
    VkInstance inst, const VkWaylandSurfaceCreateInfoKHR *info, const void *alloc, VkSurfaceKHR *out)
{
    (void)info;
    struct { uint32_t sType; const void *pNext; VkFlags flags; } sci = { 1000256000u, NULL, 0u };
    VkResult (*create)(VkInstance, const void *, const void *, VkSurfaceKHR *) =
        (VkResult (*)(VkInstance, const void *, const void *, VkSurfaceKHR *))
            real_instance_proc(inst, "vkCreateHeadlessSurfaceEXT");
    return create(inst, &sci, alloc, out);
}

PFN_vkVoidFunction test_instance_proc(VkInstance inst, const char *name) {
    if (strcmp(name, "vkDestroyInstance") == 0) return (PFN_vkVoidFunction)test_destroy_instance;
    if (strcmp(name, "vkCreateWaylandSurfaceKHR") == 0) return (PFN_vkVoidFunction)test_create_surface;
    PFN_vkVoidFunction fn = real_instance_proc(inst, name);
    if (strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
        real_surf_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)fn;
        return (PFN_vkVoidFunction)test_surf_caps;
    }
    return fn;
}

PFN_vkVoidFunction test_device_proc(VkDevice dev, const char *name) {
    PFN_vkVoidFunction fn = real_device_proc(dev, name);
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

static LinuxGpuState *open_renderer(void) {
    LinuxGpuState *st = (LinuxGpuState *)hling_create(1u, 1u,
        (const uint8_t *)k_uber_vert_spv, sizeof(k_uber_vert_spv),
        (const uint8_t *)k_uber_frag_spv, sizeof(k_uber_frag_spv));
    if (!st) {
        fprintf(stderr, "no Vulkan 1.3 device with a headless surface\n");
        exit(2);
    }
    hling_resize(st, W, H);
    return st;
}

static int32_t show(LinuxGpuState *st, uint64_t len) {
    return hling_submit_frame(st, scene, len, (float)W, (float)H, 1.0f, 0x102030ffu);
}

static VkBool32 holds(const FrameSlot *slot, const uint32_t *words, uint64_t len) {
    return memcmp(slot->instances.mapped, words, (size_t)len * sizeof(uint32_t)) == 0;
}

// Whatever changes between frames, the buffer a frame is drawn from holds exactly its scene, and
// the one the frame before it may still be reading is left alone.
static void frames_in_flight_keep_their_scene(void) {
    LinuxGpuState *st = open_renderer();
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
        CHECK(show(st, len) == HLING_SHOWN);
        CHECK(holds(&st->slots[slot], scene, len));
        if (frame > 0u) CHECK(holds(&st->slots[1u - slot], earlier, before_len));
    }
    hling_destroy(st);
}

// Work is proportional to what changed: a frame like the one before it sends nothing, and one
// changed instance is sent once to each of the two copies.
static void unchanged_instances_are_not_sent(void) {
    LinuxGpuState *st = open_renderer();
    uint64_t len = 1000u * INSTANCE_WORDS;
    for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) random_rect(scene + at);
    for (uint32_t i = 0; i < 2u; i++) CHECK(show(st, len) == HLING_SHOWN);
    uint64_t sent = hling_uploaded_bytes(st);
    for (uint32_t i = 0; i < 4u; i++) CHECK(show(st, len) == HLING_SHOWN);
    CHECK(hling_uploaded_bytes(st) == sent);
    scene[500u * INSTANCE_WORDS] ^= 0x00400000u;
    for (uint32_t i = 0; i < 4u; i++) CHECK(show(st, len) == HLING_SHOWN);
    CHECK(hling_uploaded_bytes(st) == sent + 2u * 128u);
    hling_destroy(st);
}

// The stores only grow: what is there is not sent again, also when the buffer has to be replaced.
static void stores_send_what_was_added(void) {
    LinuxGpuState *st = open_renderer();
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
        CHECK(show(st, INSTANCE_WORDS) == HLING_SHOWN);
    }
    hling_destroy(st);
}

static void picture(LinuxGpuState *st, uint64_t len, uint8_t *out) {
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
    LinuxGpuState *st = open_renderer();
    uint64_t len = 200u * INSTANCE_WORDS;
    for (uint64_t at = 0; at < len; at += INSTANCE_WORDS) random_rect(scene + at);
    CHECK(show(st, len) == HLING_SHOWN);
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
            CHECK(rc != HLING_SHOWN || holds(&st->slots[slot], scene, len) || tries > 0u);
        } while (rc == HLING_NOT_SHOWN && ++tries < 3u);
        CHECK(fault.times == 0u);
        CHECK(rc == HLING_SHOWN && tries <= 1u);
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
        for (uint32_t k = 0; k < 3u; k++) CHECK(show(st, len) == HLING_SHOWN);
        picture(st, len, got);
        CHECK(memcmp(want, got, sizeof(want)) == 0);
    }

    // A device that is lost every time ends in an error, not in a loop.
    inject(AT_SUBMIT, VK_ERROR_DEVICE_LOST, 1000u);
    uint32_t tries = 0;
    int32_t rc;
    while ((rc = show(st, len)) == HLING_NOT_SHOWN && tries < 100u) tries++;
    CHECK(rc < 0);
    inject(AT_NONE, VK_SUCCESS, 0u);
    hling_destroy(st);
}

static LinuxGpuState *open_without_window(uint32_t w, uint32_t h) {
    LinuxGpuState *st = (LinuxGpuState *)hling_create(0u, 0u, NULL, 0, NULL, 0);
    CHECK(st && hling_resize(st, w, h) == 0);
    return st;
}

// Without a window the last of several frames is what is read, at the size it was drawn, and it is
// what a renderer that never drew another one gives.
static void frames_without_a_window_can_be_read(void) {
    static uint8_t want[W * H * 4u], got[W * H * 4u];
    for (uint32_t round = 0; round < 6u; round++) {
        LinuxGpuState *st = open_without_window(W, H);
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
            CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) == HLING_SHOWN);
            if (i % 4u == 3u) CHECK(hling_read_frame(st, got, sizeof(got)) == 0);
        }
        inject(AT_SUBMIT, VK_ERROR_DEVICE_LOST, 1u);
        CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) < 0);
        inject(AT_NONE, VK_SUCCESS, 0u);
        hling_destroy(st);

        st = open_without_window(w, h);
        CHECK(hling_submit_frame(st, scene, len, (float)w, (float)h, 1.0f, 0x102030ffu) == HLING_SHOWN);
        CHECK(hling_read_frame(st, want, sizeof(want)) == 0);
        hling_destroy(st);
        CHECK(memcmp(want, got, (size_t)w * h * 4u) == 0);
    }
}

// A layer ends before this batch, so gl_InstanceIndex starts at 2. The blue
// alpha pass must cover red but fail depth wherever the later green quad drew.
static void clipped_batch_keeps_painter_order(void) {
    LinuxGpuState *st = open_without_window(32, 24);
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
    CHECK(hling_submit_frame(st, rows[0], 5 * INSTANCE_WORDS, 32, 24, 1, 0xff) == HLING_SHOWN);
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
    LinuxGpuState *st = open_without_window(64, 48);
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
        CHECK(hling_submit_frame(st, rows[1], INSTANCE_WORDS, 64, 48, 1, 0xff) == HLING_SHOWN);
        CHECK(hling_read_frame(st, plain[0][0], sizeof(plain)) == 0);
        for (unsigned c = 0; c < 3; c++) CHECK(abs(plain[16][16][c] - seam[i][c]) <= 1);
        rows[1][19] = rows[1][31] = 1;
        CHECK(hling_submit_frame(st, rows[0], 3 * INSTANCE_WORDS, 64, 48, 1, 0xff) == HLING_SHOWN);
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
    LinuxGpuState *st = open_without_window(W, H);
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
    for (unsigned i = 0; i < 3; ++i) {
        CHECK(hling_submit_frame(st, rows[0], 6 * INSTANCE_WORDS, W, H, 1, 0xff) == HLING_SHOWN);
        CHECK(hling_read_frame(st, rgba[0][0], sizeof(rgba)) == 0);
        // The 5x5 box covers 9 white texels at the inside corner and 4 just outside.
        CHECK(rgba[99][159][0] == 92 && rgba[100][160][0] == 41);
        CHECK(rgba[92][159][0] == 255 && rgba[92][160][0] == 0);
        CHECK(rgba[25][250][1] == 102 && rgba[H - 26][250][1] == 0);
    }
    hling_destroy(st);
}

// Layers and blurs draw into targets both frames in flight share, and a resize replaces them.
static void effects_survive_resizing(void) {
    LinuxGpuState *st = open_renderer();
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
        CHECK(show(st, len) == HLING_SHOWN);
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
    LinuxGpuState *st = open_renderer();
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
        if (i >= 2u && shown[i - 2u] == HLING_SHOWN) {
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
        if (shown[i] == HLING_SHOWN) CHECK(row[COMMIT_US]);
        if (!row[COMMIT_US]) continue;
        CHECK(row[PAINT_US] <= row[ACQUIRE_START_US] && row[ACQUIRE_START_US] <= row[DRAWABLE_US] && row[DRAWABLE_US] <= row[COMMIT_US]);
        CHECK(row[COMMIT_US] <= now);
        if (st->pfn_calibrate && shown[i] == HLING_SHOWN) {
            committed++;
            CHECK(row[COMMIT_US] <= row[GPU_START_US] + 50u && row[GPU_START_US] <= row[GPU_END_US] && row[GPU_END_US] <= now + 50u);
        }
        if (shown[i] == HLING_SHOWN && i + 2u < frames) CHECK(row[DISPLAY_US] > row[COMMIT_US] && row[PRESENT_RESULT] == PRESENT_TIMED);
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
    LinuxGpuState *st = open_renderer();
    VkSurfaceCapabilitiesKHR real_caps = {0};
    CHECK(real_surf_caps(st->phys, st->surface, &real_caps) == VK_SUCCESS);

    // Driver limit: requesting wider than maxImageExtent clamps instead of violating VUID.
    hling_resize(st, real_caps.maxImageExtent.width + 1024u, H);
    CHECK(show(st, 0) == HLING_SHOWN);
    CHECK(caps_override.last_ext.width == real_caps.maxImageExtent.width);
    CHECK(caps_override.last_ext.height == H);

    // Synthetic min/max extent and non-opaque composite alpha.
    caps_override.active = VK_TRUE;
    caps_override.min_ext = (VkExtent2D){ 64u, 48u };
    caps_override.max_ext = (VkExtent2D){ 256u, 128u };
    caps_override.force_alpha_mask = VK_TRUE;
    caps_override.alpha_mask = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;

    hling_resize(st, 512u, 400u);
    CHECK(show(st, 0) == HLING_SHOWN);
    CHECK(caps_override.last_ext.width == 256u && caps_override.last_ext.height == 128u);
    CHECK(caps_override.last_alpha == VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR);

    caps_override.alpha_mask = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    hling_resize(st, 16u, 12u);
    CHECK(show(st, 0) == HLING_SHOWN);
    CHECK(caps_override.last_ext.width == 64u && caps_override.last_ext.height == 48u);
    CHECK(caps_override.last_alpha == VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR);

    memset(&caps_override, 0, sizeof(caps_override));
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
    printf(failures ? "%d failures\n" : "gpu_test: ok\n", failures);
    return failures ? 1 : 0;
}
