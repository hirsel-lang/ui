#pragma once

#include <android/native_window.h>
#include <jni.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HuiAndroidHost HuiAndroidHost;

typedef struct {
    uint64_t frames_shown;
    uint64_t frames_not_shown;
    uint64_t submit_errors;
    uint64_t create_count;
    uint64_t attach_retained;
    uint64_t attach_reupload;
    uint64_t attach_errors;
    uint64_t detach_count;
    uint64_t same_window_recoveries;
    uint64_t uploaded_bytes;
    uint64_t cpu_samples;
    uint64_t cpu_total_ns;
    uint64_t cpu_max_ns;
    uint64_t max_detach_wait_ns;
    int64_t last_error;
    uint64_t is_attached;
} HuiAndroidStats;

HuiAndroidHost *hui_android_host_create(JavaVM *vm, jobject callback_global_ref);
void hui_android_host_destroy(HuiAndroidHost *host);

/* Each surface attachment carries a non-zero monotonic surface_token so stale
 * resize, pause, or destroy callbacks from a prior view cannot affect a newer
 * window sharing the same renderer. surface_destroyed blocks until the render
 * thread finishes detaching and releasing that token's ANativeWindow. */
void hui_android_host_surface_created(
    HuiAndroidHost *host, uint64_t surface_token, ANativeWindow *window, uint32_t width, uint32_t height);
void hui_android_host_surface_changed(
    HuiAndroidHost *host, uint64_t surface_token, ANativeWindow *window, uint32_t width, uint32_t height);
uint64_t hui_android_host_surface_destroyed(HuiAndroidHost *host, uint64_t surface_token);

/* Updates pause state for surface_token (ignored if stale). When unpausing,
 * returns true if an unshown frame or surface change still needs a draw. */
bool hui_android_host_set_paused(HuiAndroidHost *host, uint64_t surface_token, bool paused);

/* Queues a frame (and optional outline/image store updates) for the render
 * thread. When update_images is true:
 * - images_edited == NULL and images_edited_len == 0: treat the entire
 *   [0, images_words) image buffer as edited.
 * - images_edited != NULL and images_edited_len == 0: append-only (only words
 *   beyond what the renderer already holds are uploaded).
 * - images_edited != NULL and images_edited_len > 0: pairs of half-open
 *   [start_word, end_word) word offsets within [0, images_words] to re-upload. */
void hui_android_host_post_frame(
    HuiAndroidHost *host,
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
    uint32_t bg_rgba);
void hui_android_host_on_vsync(HuiAndroidHost *host);
void hui_android_host_get_stats(HuiAndroidHost *host, HuiAndroidStats *out);
void hui_android_host_reset_timing(HuiAndroidHost *host);
uint32_t hui_android_host_describe(HuiAndroidHost *host, char *out, uint32_t cap);

#ifdef __cplusplus
}
#endif
