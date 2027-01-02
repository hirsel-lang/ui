#define VK_USE_PLATFORM_ANDROID_KHR
#include "android_surface.h"
#include "vulkan_renderer.h"

#include <android/log.h>
#include <android/native_window_jni.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

#define LOG_TAG "HirselSurface"
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

#ifdef HUI_ANDROID_SURFACE_TEST
extern VkResult hui_test_intercept_create_surface(
    VkInstance inst,
    void *display,
    void *window,
    VkSurfaceKHR *out,
    VkResult (*real_create)(VkInstance, void *, void *, VkSurfaceKHR *));
#endif

typedef struct {
    uint32_t *words;
    uint64_t len;
    float viewport_w;
    float viewport_h;
    float scale_factor;
    uint32_t bg_rgba;
    uint64_t seq;
} FrameData;

typedef struct {
    uint32_t *words;
    uint64_t len;
    uint64_t *edited;
    uint64_t edited_len;
    bool force_full_edits;
    uint64_t gen;
} StoreData;

struct HuiAndroidHost {
    JavaVM *vm;
    jobject callback_ref;
    jmethodID mid_retry;
    jmethodID mid_error;

    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    bool quit;
    bool paused;

    uint64_t auto_surface_token;
    uint64_t latest_surface_token;
    uint64_t in_use_token;
    uint64_t detach_target_token;
    bool detach_all_requested;

    bool has_pending_attach;
    ANativeWindow *pending_attach_window;
    uint64_t pending_attach_token;
    uint32_t pending_attach_w;
    uint32_t pending_attach_h;

    bool has_pending_resize;
    uint64_t pending_resize_token;
    uint32_t pending_resize_w;
    uint32_t pending_resize_h;

    bool draw_requested;
    bool needs_draw;

    bool has_pending_frame;
    FrameData pending_frame;

    bool has_pending_outlines;
    StoreData pending_outlines;

    bool has_pending_images;
    StoreData pending_images;

    uint64_t next_frame_seq;
    uint64_t next_outlines_gen;
    uint64_t next_images_gen;

    HuiAndroidStats stats;
    char desc[256];
    uint32_t desc_len;
};

static uint64_t now_mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static uint64_t now_thread_cpu_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static VkResult android_create_surface_real(VkInstance inst, void *display, void *window, VkSurfaceKHR *out) {
    (void)display;
    if (!inst || !window || !out) return VK_ERROR_SURFACE_LOST_KHR;
    PFN_vkCreateAndroidSurfaceKHR fn =
        (PFN_vkCreateAndroidSurfaceKHR)vkGetInstanceProcAddr(inst, "vkCreateAndroidSurfaceKHR");
    if (!fn) return VK_ERROR_EXTENSION_NOT_PRESENT;
    VkAndroidSurfaceCreateInfoKHR info = {0};
    info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    info.window = (ANativeWindow *)window;
    return fn(inst, &info, NULL, out);
}

static VkResult android_create_surface(VkInstance inst, void *display, void *window, VkSurfaceKHR *out) {
#ifdef HUI_ANDROID_SURFACE_TEST
    return hui_test_intercept_create_surface(inst, display, window, out, android_create_surface_real);
#else
    return android_create_surface_real(inst, display, window, out);
#endif
}

static HuiVulkanSurface make_vulkan_surface(ANativeWindow *window) {
    HuiVulkanSurface s = {0};
    s.extension = VK_KHR_ANDROID_SURFACE_EXTENSION_NAME;
    s.display = NULL;
    s.window = window;
    s.create = android_create_surface;
    s.prefer_mailbox = VK_FALSE;
    return s;
}

static void notify_retry(HuiAndroidHost *h, JNIEnv *env) {
    if (env && h->callback_ref && h->mid_retry) {
        (*env)->CallVoidMethod(env, h->callback_ref, h->mid_retry);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
}

static void notify_error(HuiAndroidHost *h, JNIEnv *env, int32_t code) {
    if (env && h->callback_ref && h->mid_error) {
        (*env)->CallVoidMethod(env, h->callback_ref, h->mid_error, (jint)code);
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
}

static uint32_t *copy_words(const uint32_t *src, uint64_t len) {
    if (!len || !src) return NULL;
    size_t bytes = (size_t)len * sizeof(uint32_t);
    uint32_t *dst = (uint32_t *)malloc(bytes);
    if (dst) memcpy(dst, src, bytes);
    return dst;
}

static uint64_t *copy_u64s(const uint64_t *src, uint64_t len) {
    if (!len || !src) return NULL;
    size_t bytes = (size_t)len * sizeof(uint64_t);
    uint64_t *dst = (uint64_t *)malloc(bytes);
    if (dst) memcpy(dst, src, bytes);
    return dst;
}

static void *render_thread_main(void *arg) {
    HuiAndroidHost *h = (HuiAndroidHost *)arg;
    JNIEnv *env = NULL;
    bool jni_attached = false;
    if (h->vm && (*h->vm)->AttachCurrentThread(h->vm, &env, NULL) == JNI_OK) {
        jni_attached = true;
    }

    HuiVulkan *gpu = NULL;
    ANativeWindow *attached_window = NULL;
    uint64_t attached_token = 0;
    bool attached = false;
    bool need_reupload = false;
    bool frame_dirty = false;
    bool retry_due = false;
    bool retried_same_window = false;
    uint32_t surface_w = 1;
    uint32_t surface_h = 1;

    FrameData cur_frame = {0};
    StoreData cur_outlines = {0};
    StoreData cur_images = {0};
    uint64_t uploaded_outlines_gen = 0;
    uint64_t uploaded_images_gen = 0;

    for (;;) {
        bool do_quit = false;
        bool do_detach = false;
        bool do_attach = false;
        ANativeWindow *new_window = NULL;
        uint64_t new_token = 0;
        uint32_t new_w = 0, new_h = 0;
        bool do_resize = false;
        uint32_t resize_w = 0, resize_h = 0;
        bool do_draw = false;
        uint32_t *drop_frame = NULL;
        uint32_t *drop_outlines = NULL;
        uint32_t *drop_images = NULL;
        uint64_t *drop_images_edited = NULL;

        pthread_mutex_lock(&h->mu);
        for (;;) {
            if (h->has_pending_outlines) {
                drop_outlines = cur_outlines.words;
                cur_outlines = h->pending_outlines;
                memset(&h->pending_outlines, 0, sizeof(h->pending_outlines));
                h->has_pending_outlines = false;
            }
            if (h->has_pending_images) {
                /* If cur_images has not been uploaded yet and carried edits,
                 * preserve full-buffer re-upload when superseded by a newer post. */
                bool prev_unuploaded = (cur_images.gen != 0 && cur_images.gen != uploaded_images_gen);
                bool prev_had_edits = prev_unuploaded && (cur_images.edited_len > 0 || cur_images.force_full_edits);
                drop_images = cur_images.words;
                drop_images_edited = cur_images.edited;
                cur_images = h->pending_images;
                if (prev_had_edits) {
                    cur_images.force_full_edits = true;
                }
                memset(&h->pending_images, 0, sizeof(h->pending_images));
                h->has_pending_images = false;
            }
            if (h->has_pending_frame) {
                drop_frame = cur_frame.words;
                cur_frame = h->pending_frame;
                memset(&h->pending_frame, 0, sizeof(h->pending_frame));
                h->has_pending_frame = false;
                frame_dirty = true;
            }

            bool detach_needed = attached_window != NULL &&
                (h->detach_all_requested ||
                 (h->detach_target_token != 0 && h->detach_target_token == attached_token) ||
                 h->has_pending_attach);
            if (detach_needed) {
                do_detach = true;
                if (!h->has_pending_attach) h->draw_requested = false;
                break;
            }
            if (attached_window == NULL && (h->detach_all_requested || h->detach_target_token != 0)) {
                h->detach_all_requested = false;
                h->detach_target_token = 0;
                h->in_use_token = 0;
                pthread_cond_broadcast(&h->cv);
            }
            if (h->quit) {
                do_quit = true;
                break;
            }
            if (h->has_pending_attach) {
                do_attach = true;
                new_window = h->pending_attach_window;
                new_token = h->pending_attach_token;
                new_w = h->pending_attach_w;
                new_h = h->pending_attach_h;
                h->pending_attach_window = NULL;
                h->pending_attach_token = 0;
                h->has_pending_attach = false;
                h->in_use_token = new_token;
                break;
            }
            if (h->has_pending_resize) {
                uint64_t rtok = h->pending_resize_token;
                resize_w = h->pending_resize_w;
                resize_h = h->pending_resize_h;
                h->has_pending_resize = false;
                h->pending_resize_token = 0;
                if (attached && (rtok == 0 || rtok == attached_token)) {
                    do_resize = true;
                    break;
                }
            }
            if (h->draw_requested) {
                h->draw_requested = false;
                if (attached && gpu && !h->paused && cur_frame.seq > 0 && (frame_dirty || retry_due)) {
                    do_draw = true;
                    break;
                }
            }
            if (drop_frame || drop_outlines || drop_images) {
                break;
            }
            pthread_cond_wait(&h->cv, &h->mu);
        }
        pthread_mutex_unlock(&h->mu);

        free(drop_frame);
        free(drop_outlines);
        free(drop_images);
        free(drop_images_edited);

        if (do_detach) {
            if (gpu) {
                hui_vulkan_detach(gpu);
            }
            if (attached_window) {
                ANativeWindow_release(attached_window);
                attached_window = NULL;
            }
            uint64_t detached_tok = attached_token;
            attached_token = 0;
            attached = false;
            retry_due = false;
            retried_same_window = false;
            pthread_mutex_lock(&h->mu);
            if (h->in_use_token == detached_tok) h->in_use_token = 0;
            if (h->detach_target_token == detached_tok) h->detach_target_token = 0;
            h->detach_all_requested = false;
            h->stats.detach_count++;
            h->stats.is_attached = 0;
            pthread_cond_broadcast(&h->cv);
            pthread_mutex_unlock(&h->mu);
            continue;
        }

        if (do_quit) {
            break;
        }

        if (do_attach) {
            if (!new_window) {
                pthread_mutex_lock(&h->mu);
                if (h->in_use_token == new_token) h->in_use_token = 0;
                pthread_cond_broadcast(&h->cv);
                pthread_mutex_unlock(&h->mu);
                continue;
            }
            if (new_w == 0) {
                int32_t ww = ANativeWindow_getWidth(new_window);
                new_w = ww > 0 ? (uint32_t)ww : 1u;
            }
            if (new_h == 0) {
                int32_t wh = ANativeWindow_getHeight(new_window);
                new_h = wh > 0 ? (uint32_t)wh : 1u;
            }
            surface_w = new_w;
            surface_h = new_h;
            HuiVulkanSurface surf = make_vulkan_surface(new_window);

            if (!gpu) {
                gpu = hui_vulkan_create(surf, NULL, 0, NULL, 0);
                if (!gpu) {
                    ANativeWindow_release(new_window);
                    attached = false;
                    attached_token = 0;
                    pthread_mutex_lock(&h->mu);
                    if (h->in_use_token == new_token) h->in_use_token = 0;
                    if (h->detach_target_token == new_token) h->detach_target_token = 0;
                    h->stats.attach_errors++;
                    h->stats.last_error = VK_ERROR_INITIALIZATION_FAILED;
                    h->stats.is_attached = 0;
                    pthread_cond_broadcast(&h->cv);
                    pthread_mutex_unlock(&h->mu);
                    notify_error(h, env, VK_ERROR_INITIALIZATION_FAILED);
                    continue;
                }
                attached_window = new_window;
                attached_token = new_token;
                attached = true;
                need_reupload = true;
                retried_same_window = false;
                frame_dirty = true;
                hui_vulkan_resize(gpu, surface_w, surface_h);
                uint8_t dbuf[256] = {0};
                uint32_t dlen = hui_vulkan_describe(gpu, dbuf, sizeof(dbuf));
                pthread_mutex_lock(&h->mu);
                h->stats.create_count++;
                h->stats.is_attached = 1;
                h->needs_draw = true;
                h->desc_len = dlen < sizeof(h->desc) - 1 ? dlen : (uint32_t)(sizeof(h->desc) - 1);
                memcpy(h->desc, dbuf, h->desc_len);
                h->desc[h->desc_len] = '\0';
                pthread_mutex_unlock(&h->mu);
                LOGI("created Vulkan renderer: %s (%ux%u)", h->desc, surface_w, surface_h);
            } else {
                int32_t rc = hui_vulkan_attach(gpu, surf);
                if (rc == HUI_VULKAN_RETAINED || rc == HUI_VULKAN_REUPLOAD) {
                    attached_window = new_window;
                    attached_token = new_token;
                    attached = true;
                    retried_same_window = false;
                    frame_dirty = true;
                    if (rc == HUI_VULKAN_REUPLOAD) {
                        need_reupload = true;
                    }
                    hui_vulkan_resize(gpu, surface_w, surface_h);
                    pthread_mutex_lock(&h->mu);
                    if (rc == HUI_VULKAN_RETAINED) h->stats.attach_retained++;
                    else h->stats.attach_reupload++;
                    h->stats.is_attached = 1;
                    h->needs_draw = true;
                    pthread_mutex_unlock(&h->mu);
                } else {
                    ANativeWindow_release(new_window);
                    attached = false;
                    attached_token = 0;
                    pthread_mutex_lock(&h->mu);
                    if (h->in_use_token == new_token) h->in_use_token = 0;
                    if (h->detach_target_token == new_token) h->detach_target_token = 0;
                    h->stats.attach_errors++;
                    h->stats.last_error = rc;
                    h->stats.is_attached = 0;
                    pthread_cond_broadcast(&h->cv);
                    pthread_mutex_unlock(&h->mu);
                    notify_error(h, env, rc);
                }
            }
            continue;
        }

        if (do_resize) {
            if (resize_w > 0 && resize_h > 0) {
                bool size_changed = (resize_w != surface_w || resize_h != surface_h);
                surface_w = resize_w;
                surface_h = resize_h;
                if (gpu && size_changed && attached && attached_window) {
                    /* Android's VkSurfaceKHR can keep reporting the prior
                     * currentExtent after surfaceChanged until recreated.
                     * Detach + attach retains VkDevice and uploads while
                     * refreshing VkSurfaceCapabilitiesKHR for the new size. */
                    hui_vulkan_detach(gpu);
                    HuiVulkanSurface surf = make_vulkan_surface(attached_window);
                    int32_t arc = hui_vulkan_attach(gpu, surf);
                    if (arc == HUI_VULKAN_RETAINED || arc == HUI_VULKAN_REUPLOAD) {
                        retried_same_window = false;
                        if (arc == HUI_VULKAN_REUPLOAD) {
                            need_reupload = true;
                        }
                        hui_vulkan_resize(gpu, surface_w, surface_h);
                        pthread_mutex_lock(&h->mu);
                        if (arc == HUI_VULKAN_RETAINED) h->stats.attach_retained++;
                        else h->stats.attach_reupload++;
                        h->stats.is_attached = 1;
                        h->needs_draw = true;
                        pthread_mutex_unlock(&h->mu);
                    } else {
                        ANativeWindow_release(attached_window);
                        attached_window = NULL;
                        uint64_t lost_tok = attached_token;
                        attached_token = 0;
                        attached = false;
                        retry_due = false;
                        pthread_mutex_lock(&h->mu);
                        if (h->in_use_token == lost_tok) h->in_use_token = 0;
                        if (h->detach_target_token == lost_tok) h->detach_target_token = 0;
                        h->stats.attach_errors++;
                        h->stats.last_error = arc;
                        h->stats.is_attached = 0;
                        pthread_cond_broadcast(&h->cv);
                        pthread_mutex_unlock(&h->mu);
                        notify_error(h, env, arc);
                    }
                } else if (gpu) {
                    hui_vulkan_resize(gpu, surface_w, surface_h);
                }
                frame_dirty = true;
            }
            continue;
        }

        if (do_draw && attached && gpu) {
            uint64_t cpu_start = now_thread_cpu_ns();
            int32_t up_rc = 0;
            if (need_reupload || uploaded_outlines_gen != cur_outlines.gen) {
                up_rc = hui_vulkan_upload_outlines(gpu, cur_outlines.words, cur_outlines.len);
                if (up_rc == 0) uploaded_outlines_gen = cur_outlines.gen;
            }
            if (up_rc == 0 && (need_reupload || uploaded_images_gen != cur_images.gen)) {
                const uint64_t *ed = NULL;
                uint64_t ed_len = 0;
                uint64_t full_span[2] = { 0, cur_images.len };
                if (uploaded_images_gen != cur_images.gen) {
                    if (cur_images.force_full_edits && cur_images.len > 0) {
                        ed = full_span;
                        ed_len = 2;
                    } else if (cur_images.edited && cur_images.edited_len > 0) {
                        ed = cur_images.edited;
                        ed_len = cur_images.edited_len;
                    }
                }
                up_rc = hui_vulkan_upload_images(gpu, cur_images.words, cur_images.len, ed, ed_len);
                if (up_rc == 0) {
                    uploaded_images_gen = cur_images.gen;
                    cur_images.force_full_edits = false;
                }
            }
            if (up_rc == 0) {
                need_reupload = false;
            }

            int32_t rc = up_rc;
            if (rc == 0) {
                float vpw = cur_frame.viewport_w > 0.0f
                    ? cur_frame.viewport_w
                    : (float)surface_w / (cur_frame.scale_factor > 0.0f ? cur_frame.scale_factor : 1.0f);
                float vph = cur_frame.viewport_h > 0.0f
                    ? cur_frame.viewport_h
                    : (float)surface_h / (cur_frame.scale_factor > 0.0f ? cur_frame.scale_factor : 1.0f);
                rc = hui_vulkan_submit_frame(
                    gpu,
                    cur_frame.words,
                    cur_frame.len,
                    vpw,
                    vph,
                    cur_frame.scale_factor,
                    cur_frame.bg_rgba);
            }
            uint64_t cpu_elapsed = now_thread_cpu_ns() - cpu_start;
            uint64_t bytes = hui_vulkan_uploaded_bytes(gpu);

            if (rc == HUI_VULKAN_SHOWN) {
                frame_dirty = false;
                retry_due = false;
                retried_same_window = false;
                pthread_mutex_lock(&h->mu);
                h->stats.frames_shown++;
                h->stats.uploaded_bytes = bytes;
                h->stats.cpu_samples++;
                h->stats.cpu_total_ns += cpu_elapsed;
                if (cpu_elapsed > h->stats.cpu_max_ns) h->stats.cpu_max_ns = cpu_elapsed;
                if (cur_frame.seq == h->next_frame_seq &&
                    !h->has_pending_attach &&
                    !h->has_pending_resize &&
                    h->in_use_token == h->latest_surface_token) {
                    h->needs_draw = false;
                }
                pthread_mutex_unlock(&h->mu);
            } else if (rc == HUI_VULKAN_NOT_SHOWN) {
                need_reupload = true;
                retry_due = true;
                pthread_mutex_lock(&h->mu);
                h->stats.frames_not_shown++;
                h->stats.uploaded_bytes = bytes;
                h->needs_draw = true;
                pthread_mutex_unlock(&h->mu);
                notify_retry(h, env);
            } else {
                hui_vulkan_detach(gpu);

                bool window_taken = false;
                pthread_mutex_lock(&h->mu);
                h->stats.submit_errors++;
                h->stats.uploaded_bytes = bytes;
                window_taken = h->detach_all_requested ||
                    (h->detach_target_token != 0 && h->detach_target_token == attached_token) ||
                    h->has_pending_attach ||
                    h->quit;
                pthread_mutex_unlock(&h->mu);

                if (!window_taken && !retried_same_window && attached_window) {
                    retried_same_window = true;
                    HuiVulkanSurface surf = make_vulkan_surface(attached_window);
                    int32_t arc = hui_vulkan_attach(gpu, surf);
                    if (arc == HUI_VULKAN_RETAINED || arc == HUI_VULKAN_REUPLOAD) {
                        attached = true;
                        retry_due = true;
                        if (arc == HUI_VULKAN_REUPLOAD) need_reupload = true;
                        hui_vulkan_resize(gpu, surface_w, surface_h);
                        pthread_mutex_lock(&h->mu);
                        h->stats.same_window_recoveries++;
                        if (arc == HUI_VULKAN_RETAINED) h->stats.attach_retained++;
                        else h->stats.attach_reupload++;
                        h->stats.is_attached = 1;
                        h->needs_draw = true;
                        pthread_mutex_unlock(&h->mu);
                        notify_retry(h, env);
                    } else {
                        ANativeWindow_release(attached_window);
                        attached_window = NULL;
                        uint64_t lost_tok = attached_token;
                        attached_token = 0;
                        attached = false;
                        retry_due = false;
                        pthread_mutex_lock(&h->mu);
                        if (h->in_use_token == lost_tok) h->in_use_token = 0;
                        if (h->detach_target_token == lost_tok) h->detach_target_token = 0;
                        h->stats.attach_errors++;
                        h->stats.last_error = arc;
                        h->stats.is_attached = 0;
                        pthread_cond_broadcast(&h->cv);
                        pthread_mutex_unlock(&h->mu);
                        notify_error(h, env, arc);
                    }
                } else {
                    if (attached_window) {
                        ANativeWindow_release(attached_window);
                        attached_window = NULL;
                    }
                    uint64_t lost_tok = attached_token;
                    attached_token = 0;
                    attached = false;
                    retry_due = false;
                    pthread_mutex_lock(&h->mu);
                    if (h->in_use_token == lost_tok) h->in_use_token = 0;
                    if (h->detach_target_token == lost_tok) h->detach_target_token = 0;
                    h->detach_all_requested = false;
                    if (!window_taken) h->stats.last_error = rc;
                    h->stats.is_attached = 0;
                    pthread_cond_broadcast(&h->cv);
                    pthread_mutex_unlock(&h->mu);
                    if (!window_taken) {
                        notify_error(h, env, rc);
                    }
                }
            }
        }
    }

    if (gpu) {
        hui_vulkan_detach(gpu);
        hui_vulkan_destroy(gpu);
        gpu = NULL;
    }
    if (attached_window) {
        ANativeWindow_release(attached_window);
        attached_window = NULL;
    }
    pthread_mutex_lock(&h->mu);
    h->in_use_token = 0;
    h->detach_target_token = 0;
    h->detach_all_requested = false;
    h->stats.is_attached = 0;
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);

    free(cur_frame.words);
    free(cur_outlines.words);
    free(cur_images.words);
    free(cur_images.edited);

    if (jni_attached && h->vm) {
        (*h->vm)->DetachCurrentThread(h->vm);
    }
    return NULL;
}

HuiAndroidHost *hui_android_host_create(JavaVM *vm, jobject callback_global_ref) {
    HuiAndroidHost *h = (HuiAndroidHost *)calloc(1, sizeof(HuiAndroidHost));
    if (!h) return NULL;
    h->vm = vm;
    h->callback_ref = callback_global_ref;
    if (vm && callback_global_ref) {
        JNIEnv *env = NULL;
        if ((*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6) != JNI_OK || !env) {
            LOGE("hui_android_host_create: failed to obtain JNIEnv");
            free(h);
            return NULL;
        }
        jclass cls = (*env)->GetObjectClass(env, callback_global_ref);
        if (!cls) {
            LOGE("hui_android_host_create: GetObjectClass failed");
            free(h);
            return NULL;
        }
        h->mid_retry = (*env)->GetMethodID(env, cls, "onRetryNeeded", "()V");
        if (!h->mid_retry || (*env)->ExceptionCheck(env)) {
            LOGE("hui_android_host_create: missing JNI callback onRetryNeeded()V (keep via proguard-rules.pro)");
            (*env)->DeleteLocalRef(env, cls);
            free(h);
            return NULL;
        }
        h->mid_error = (*env)->GetMethodID(env, cls, "onRendererError", "(I)V");
        if (!h->mid_error || (*env)->ExceptionCheck(env)) {
            LOGE("hui_android_host_create: missing JNI callback onRendererError(I)V (keep via proguard-rules.pro)");
            (*env)->DeleteLocalRef(env, cls);
            free(h);
            return NULL;
        }
        (*env)->DeleteLocalRef(env, cls);
    }
    pthread_mutex_init(&h->mu, NULL);
    pthread_cond_init(&h->cv, NULL);
    if (pthread_create(&h->thread, NULL, render_thread_main, h) != 0) {
        pthread_cond_destroy(&h->cv);
        pthread_mutex_destroy(&h->mu);
        free(h);
        return NULL;
    }
    return h;
}

void hui_android_host_destroy(HuiAndroidHost *h) {
    if (!h) return;
    ANativeWindow *stale = NULL;
    pthread_mutex_lock(&h->mu);
    if (h->has_pending_attach && h->pending_attach_window) {
        stale = h->pending_attach_window;
        h->pending_attach_window = NULL;
        h->pending_attach_token = 0;
        h->has_pending_attach = false;
    }
    h->quit = true;
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);
    if (stale) ANativeWindow_release(stale);

    pthread_join(h->thread, NULL);

    free(h->pending_frame.words);
    free(h->pending_outlines.words);
    free(h->pending_images.words);
    free(h->pending_images.edited);

    if (h->vm && h->callback_ref) {
        JNIEnv *env = NULL;
        if ((*h->vm)->GetEnv(h->vm, (void **)&env, JNI_VERSION_1_6) == JNI_OK && env) {
            (*env)->DeleteGlobalRef(env, h->callback_ref);
        }
    }
    pthread_cond_destroy(&h->cv);
    pthread_mutex_destroy(&h->mu);
    free(h);
}

void hui_android_host_surface_created(
    HuiAndroidHost *h, uint64_t surface_token, ANativeWindow *window, uint32_t width, uint32_t height)
{
    if (!h || !window) return;
    ANativeWindow_acquire(window);
    ANativeWindow *stale = NULL;
    pthread_mutex_lock(&h->mu);
    uint64_t tok = surface_token != 0 ? surface_token : ++h->auto_surface_token;
    if (h->has_pending_attach) stale = h->pending_attach_window;
    h->latest_surface_token = tok;
    h->paused = false;
    h->pending_attach_window = window;
    h->pending_attach_token = tok;
    h->pending_attach_w = width;
    h->pending_attach_h = height;
    h->has_pending_attach = true;
    /* Discard any queued resize belonging to a prior surface. */
    h->has_pending_resize = false;
    h->pending_resize_token = 0;
    h->needs_draw = true;
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);
    if (stale) ANativeWindow_release(stale);
}

void hui_android_host_surface_changed(
    HuiAndroidHost *h, uint64_t surface_token, ANativeWindow *window, uint32_t width, uint32_t height)
{
    (void)window;
    if (!h) return;
    pthread_mutex_lock(&h->mu);
    if (surface_token != 0 && surface_token != h->latest_surface_token) {
        pthread_mutex_unlock(&h->mu);
        return;
    }
    if (h->has_pending_attach && (surface_token == 0 || h->pending_attach_token == surface_token)) {
        h->pending_attach_w = width;
        h->pending_attach_h = height;
    } else {
        h->pending_resize_token = surface_token;
        h->pending_resize_w = width;
        h->pending_resize_h = height;
        h->has_pending_resize = true;
    }
    h->needs_draw = true;
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);
}

uint64_t hui_android_host_surface_destroyed(HuiAndroidHost *h, uint64_t surface_token) {
    if (!h) return 0;
    uint64_t start = now_mono_ns();
    ANativeWindow *stale = NULL;
    pthread_mutex_lock(&h->mu);
    if (surface_token == 0) {
        if (h->has_pending_attach) {
            stale = h->pending_attach_window;
            h->pending_attach_window = NULL;
            h->pending_attach_token = 0;
            h->has_pending_attach = false;
        }
        h->has_pending_resize = false;
        h->pending_resize_token = 0;
        h->latest_surface_token = 0;
        h->draw_requested = false;
        if (h->in_use_token != 0) {
            h->detach_all_requested = true;
            pthread_cond_broadcast(&h->cv);
            while (h->in_use_token != 0 && !h->quit) {
                pthread_cond_wait(&h->cv, &h->mu);
            }
        }
    } else {
        if (h->has_pending_attach && h->pending_attach_token == surface_token) {
            stale = h->pending_attach_window;
            h->pending_attach_window = NULL;
            h->pending_attach_token = 0;
            h->has_pending_attach = false;
        }
        if (h->has_pending_resize && h->pending_resize_token == surface_token) {
            h->has_pending_resize = false;
            h->pending_resize_token = 0;
        }
        if (h->latest_surface_token == surface_token) {
            h->latest_surface_token = 0;
            h->draw_requested = false;
        }
        if (h->in_use_token == surface_token) {
            h->detach_target_token = surface_token;
            if (h->latest_surface_token == 0) h->draw_requested = false;
            pthread_cond_broadcast(&h->cv);
            while (h->in_use_token == surface_token && !h->quit) {
                pthread_cond_wait(&h->cv, &h->mu);
            }
        }
    }
    uint64_t elapsed = now_mono_ns() - start;
    if (elapsed > h->stats.max_detach_wait_ns) {
        h->stats.max_detach_wait_ns = elapsed;
    }
    pthread_mutex_unlock(&h->mu);
    if (stale) ANativeWindow_release(stale);
    return elapsed;
}

bool hui_android_host_set_paused(HuiAndroidHost *h, uint64_t surface_token, bool paused) {
    if (!h) return false;
    bool need_draw = false;
    pthread_mutex_lock(&h->mu);
    if (surface_token != 0 && surface_token != h->latest_surface_token) {
        pthread_mutex_unlock(&h->mu);
        return false;
    }
    h->paused = paused;
    if (paused) {
        h->draw_requested = false;
    } else {
        need_draw = h->needs_draw;
    }
    pthread_cond_broadcast(&h->cv);
    pthread_mutex_unlock(&h->mu);
    return need_draw;
}

void hui_android_host_post_frame(
    HuiAndroidHost *h,
    const uint32_t *instances,
    uint64_t instances_words,
    const uint32_t *outlines,
    uint64_t outlines_words,
    bool update_outlines,
    const uint32_t *images,
    uint64_t images_words,
    const uint64_t *images_edited,
    uint64_t images_edited_len,
    bool update_images,
    float viewport_w,
    float viewport_h,
    float scale_factor,
    uint32_t bg_rgba)
{
    if (!h) return;
    uint32_t *inst_copy = copy_words(instances, instances_words);
    if (instances_words > 0 && !inst_copy) return;

    uint32_t *out_copy = NULL;
    if (update_outlines) {
        out_copy = copy_words(outlines, outlines_words);
        if (outlines_words > 0 && !out_copy) {
            free(inst_copy);
            return;
        }
    }
    uint32_t *img_copy = NULL;
    uint64_t *ed_copy = NULL;
    bool req_full_edits = false;
    if (update_images) {
        img_copy = copy_words(images, images_words);
        if (images_words > 0 && !img_copy) {
            free(inst_copy);
            free(out_copy);
            return;
        }
        if (images_edited == NULL && images_edited_len == 0) {
            req_full_edits = images_words > 0;
        } else if (images_edited_len > 0) {
            ed_copy = copy_u64s(images_edited, images_edited_len);
            if (!ed_copy) {
                free(inst_copy);
                free(out_copy);
                free(img_copy);
                return;
            }
        }
    }

    uint32_t *drop_inst = NULL;
    uint32_t *drop_out = NULL;
    uint32_t *drop_img = NULL;
    uint64_t *drop_ed = NULL;

    pthread_mutex_lock(&h->mu);
    if (h->has_pending_frame) drop_inst = h->pending_frame.words;
    h->pending_frame.words = inst_copy;
    h->pending_frame.len = instances_words;
    h->pending_frame.viewport_w = viewport_w;
    h->pending_frame.viewport_h = viewport_h;
    h->pending_frame.scale_factor = scale_factor;
    h->pending_frame.bg_rgba = bg_rgba;
    h->pending_frame.seq = ++h->next_frame_seq;
    h->has_pending_frame = true;
    h->needs_draw = true;

    if (update_outlines) {
        if (h->has_pending_outlines) drop_out = h->pending_outlines.words;
        h->pending_outlines.words = out_copy;
        h->pending_outlines.len = outlines_words;
        h->pending_outlines.gen = ++h->next_outlines_gen;
        h->has_pending_outlines = true;
    }
    if (update_images) {
        bool full = req_full_edits;
        if (h->has_pending_images) {
            drop_img = h->pending_images.words;
            drop_ed = h->pending_images.edited;
            if (h->pending_images.edited_len > 0 || h->pending_images.force_full_edits) {
                full = true;
            }
        }
        h->pending_images.words = img_copy;
        h->pending_images.len = images_words;
        if (full) {
            free(ed_copy);
            ed_copy = NULL;
            h->pending_images.edited = NULL;
            h->pending_images.edited_len = 0;
        } else {
            h->pending_images.edited = ed_copy;
            h->pending_images.edited_len = images_edited_len;
        }
        h->pending_images.force_full_edits = full;
        h->pending_images.gen = ++h->next_images_gen;
        h->has_pending_images = true;
    }
    pthread_mutex_unlock(&h->mu);

    free(drop_inst);
    free(drop_out);
    free(drop_img);
    free(drop_ed);
}

void hui_android_host_on_vsync(HuiAndroidHost *h) {
    if (!h) return;
    pthread_mutex_lock(&h->mu);
    if (!h->paused) {
        h->draw_requested = true;
        pthread_cond_signal(&h->cv);
    }
    pthread_mutex_unlock(&h->mu);
}

void hui_android_host_get_stats(HuiAndroidHost *h, HuiAndroidStats *out) {
    if (!h || !out) return;
    pthread_mutex_lock(&h->mu);
    *out = h->stats;
    pthread_mutex_unlock(&h->mu);
}

void hui_android_host_reset_timing(HuiAndroidHost *h) {
    if (!h) return;
    pthread_mutex_lock(&h->mu);
    h->stats.cpu_samples = 0;
    h->stats.cpu_total_ns = 0;
    h->stats.cpu_max_ns = 0;
    pthread_mutex_unlock(&h->mu);
}

uint32_t hui_android_host_describe(HuiAndroidHost *h, char *out, uint32_t cap) {
    if (!h || !out || cap == 0) return 0;
    pthread_mutex_lock(&h->mu);
    uint32_t n = h->desc_len < cap - 1 ? h->desc_len : cap - 1;
    memcpy(out, h->desc, n);
    out[n] = '\0';
    pthread_mutex_unlock(&h->mu);
    return n;
}

// ---- JNI bindings for ai.hirsel.ui.HirselRenderer ----

static void throw_illegal_arg(JNIEnv *env, const char *msg) {
    jclass ex = (*env)->FindClass(env, "java/lang/IllegalArgumentException");
    if (ex) {
        (*env)->ThrowNew(env, ex, msg);
        (*env)->DeleteLocalRef(env, ex);
    }
}

static bool validate_direct_buf(
    JNIEnv *env, jobject buf, jlong words, const char *name, const uint32_t **out_ptr)
{
    *out_ptr = NULL;
    if (words < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s word count must be >= 0", name);
        throw_illegal_arg(env, msg);
        return false;
    }
    if (words == 0) {
        if (buf != NULL && (*env)->GetDirectBufferAddress(env, buf) == NULL) {
            char msg[128];
            snprintf(msg, sizeof(msg), "%s must be a direct ByteBuffer", name);
            throw_illegal_arg(env, msg);
            return false;
        }
        return true;
    }
    if (!buf) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s buffer is null for non-zero word count", name);
        throw_illegal_arg(env, msg);
        return false;
    }
    void *addr = (*env)->GetDirectBufferAddress(env, buf);
    jlong cap = (*env)->GetDirectBufferCapacity(env, buf);
    if (!addr || cap < 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s must be a direct ByteBuffer", name);
        throw_illegal_arg(env, msg);
        return false;
    }
    if ((uint64_t)words > (uint64_t)cap / sizeof(uint32_t)) {
        char msg[160];
        snprintf(msg, sizeof(msg), "%s word count (%lld) exceeds buffer capacity (%lld bytes)",
                 name, (long long)words, (long long)cap);
        throw_illegal_arg(env, msg);
        return false;
    }
    *out_ptr = (const uint32_t *)addr;
    return true;
}

JNIEXPORT jlong JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeCreate(JNIEnv *env, jobject thiz) {
    JavaVM *vm = NULL;
    if ((*env)->GetJavaVM(env, &vm) != JNI_OK) return 0;
    jobject global = (*env)->NewGlobalRef(env, thiz);
    if (!global) return 0;
    HuiAndroidHost *host = hui_android_host_create(vm, global);
    if (!host) {
        (*env)->DeleteGlobalRef(env, global);
        return 0;
    }
    return (jlong)(intptr_t)host;
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeDestroy(JNIEnv *env, jobject thiz, jlong ptr) {
    (void)env;
    (void)thiz;
    hui_android_host_destroy((HuiAndroidHost *)(intptr_t)ptr);
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeSurfaceCreated(
    JNIEnv *env, jobject thiz, jlong ptr, jlong surface_token, jobject surface, jint width, jint height)
{
    (void)thiz;
    HuiAndroidHost *host = (HuiAndroidHost *)(intptr_t)ptr;
    if (!host || !surface) return;
    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    if (!win) return;
    hui_android_host_surface_created(
        host,
        (uint64_t)surface_token,
        win,
        width > 0 ? (uint32_t)width : 0u,
        height > 0 ? (uint32_t)height : 0u);
    ANativeWindow_release(win);
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeSurfaceChanged(
    JNIEnv *env, jobject thiz, jlong ptr, jlong surface_token, jobject surface, jint width, jint height)
{
    (void)thiz;
    HuiAndroidHost *host = (HuiAndroidHost *)(intptr_t)ptr;
    if (!host || !surface) return;
    ANativeWindow *win = ANativeWindow_fromSurface(env, surface);
    if (!win) return;
    hui_android_host_surface_changed(
        host,
        (uint64_t)surface_token,
        win,
        width > 0 ? (uint32_t)width : 0u,
        height > 0 ? (uint32_t)height : 0u);
    ANativeWindow_release(win);
}

JNIEXPORT jlong JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeSurfaceDestroyed(
    JNIEnv *env, jobject thiz, jlong ptr, jlong surface_token)
{
    (void)env;
    (void)thiz;
    return (jlong)hui_android_host_surface_destroyed((HuiAndroidHost *)(intptr_t)ptr, (uint64_t)surface_token);
}

JNIEXPORT jboolean JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeSetPaused(
    JNIEnv *env, jobject thiz, jlong ptr, jlong surface_token, jboolean paused)
{
    (void)env;
    (void)thiz;
    bool need_draw = hui_android_host_set_paused(
        (HuiAndroidHost *)(intptr_t)ptr, (uint64_t)surface_token, paused != JNI_FALSE);
    return need_draw ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativePostFrame(
    JNIEnv *env,
    jobject thiz,
    jlong ptr,
    jobject instances_buf,
    jlong instances_words,
    jobject outlines_buf,
    jlong outlines_words,
    jboolean update_outlines,
    jobject images_buf,
    jlong images_words,
    jlongArray images_edited_arr,
    jboolean update_images,
    jfloat viewport_w,
    jfloat viewport_h,
    jfloat scale_factor,
    jint bg_rgba)
{
    (void)thiz;
    HuiAndroidHost *host = (HuiAndroidHost *)(intptr_t)ptr;
    if (!host) return;

    const uint32_t *inst = NULL;
    const uint32_t *outl = NULL;
    const uint32_t *imgs = NULL;
    if (!validate_direct_buf(env, instances_buf, instances_words, "instances", &inst)) return;
    if (update_outlines != JNI_FALSE) {
        if (!validate_direct_buf(env, outlines_buf, outlines_words, "outlines", &outl)) return;
    }
    if (update_images != JNI_FALSE) {
        if (!validate_direct_buf(env, images_buf, images_words, "images", &imgs)) return;
    }

    uint64_t *ed_buf = NULL;
    const uint64_t *ed_arg = NULL;
    uint64_t ed_len = 0;
    uint64_t append_only_sentinel = 0;

    if (update_images != JNI_FALSE && images_edited_arr != NULL) {
        jsize n = (*env)->GetArrayLength(env, images_edited_arr);
        if ((n & 1) != 0) {
            throw_illegal_arg(env, "imagesEdited length must be even ([startWord, endWord) pairs)");
            return;
        }
        if (n == 0) {
            ed_arg = &append_only_sentinel;
            ed_len = 0;
        } else {
            ed_buf = (uint64_t *)malloc((size_t)n * sizeof(uint64_t));
            if (!ed_buf) return;
            jlong *elems = (*env)->GetLongArrayElements(env, images_edited_arr, NULL);
            if (!elems) {
                free(ed_buf);
                return;
            }
            bool bad = false;
            for (jsize i = 0; i < n; i += 2) {
                jlong s = elems[i];
                jlong e = elems[i + 1];
                if (s < 0 || e < s || e > images_words) {
                    bad = true;
                    break;
                }
                ed_buf[i] = (uint64_t)s;
                ed_buf[i + 1] = (uint64_t)e;
            }
            (*env)->ReleaseLongArrayElements(env, images_edited_arr, elems, JNI_ABORT);
            if (bad) {
                free(ed_buf);
                throw_illegal_arg(env, "imagesEdited span out of bounds for imagesWords");
                return;
            }
            ed_arg = ed_buf;
            ed_len = (uint64_t)n;
        }
    }

    hui_android_host_post_frame(
        host,
        inst,
        (uint64_t)instances_words,
        outl,
        update_outlines != JNI_FALSE ? (uint64_t)outlines_words : 0u,
        update_outlines != JNI_FALSE,
        imgs,
        update_images != JNI_FALSE ? (uint64_t)images_words : 0u,
        ed_arg,
        ed_len,
        update_images != JNI_FALSE,
        viewport_w,
        viewport_h,
        scale_factor,
        (uint32_t)bg_rgba);
    free(ed_buf);
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeOnVsync(JNIEnv *env, jobject thiz, jlong ptr) {
    (void)env;
    (void)thiz;
    hui_android_host_on_vsync((HuiAndroidHost *)(intptr_t)ptr);
}

JNIEXPORT jlongArray JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeGetStats(JNIEnv *env, jobject thiz, jlong ptr) {
    (void)thiz;
    HuiAndroidStats st = {0};
    hui_android_host_get_stats((HuiAndroidHost *)(intptr_t)ptr, &st);
    jlong vals[16] = {
        (jlong)st.frames_shown,
        (jlong)st.frames_not_shown,
        (jlong)st.submit_errors,
        (jlong)st.create_count,
        (jlong)st.attach_retained,
        (jlong)st.attach_reupload,
        (jlong)st.attach_errors,
        (jlong)st.detach_count,
        (jlong)st.same_window_recoveries,
        (jlong)st.uploaded_bytes,
        (jlong)st.cpu_samples,
        (jlong)st.cpu_total_ns,
        (jlong)st.cpu_max_ns,
        (jlong)st.max_detach_wait_ns,
        (jlong)st.last_error,
        (jlong)st.is_attached,
    };
    jlongArray arr = (*env)->NewLongArray(env, 16);
    if (arr) (*env)->SetLongArrayRegion(env, arr, 0, 16, vals);
    return arr;
}

JNIEXPORT void JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeResetTiming(JNIEnv *env, jobject thiz, jlong ptr) {
    (void)env;
    (void)thiz;
    hui_android_host_reset_timing((HuiAndroidHost *)(intptr_t)ptr);
}

JNIEXPORT jstring JNICALL
Java_ai_hirsel_ui_HirselRenderer_nativeDescribe(JNIEnv *env, jobject thiz, jlong ptr) {
    (void)thiz;
    char buf[256] = {0};
    hui_android_host_describe((HuiAndroidHost *)(intptr_t)ptr, buf, sizeof(buf));
    return (*env)->NewStringUTF(env, buf);
}
