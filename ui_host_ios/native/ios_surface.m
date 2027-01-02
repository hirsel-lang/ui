#import "ios_surface.h"
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "metal_renderer.h"

// A replacement renderer must stay healthy (no lost frames) for at least this many
// shown frames and wall time before another FAILED recovery is permitted. This stays
// safely above the shared core's 8-consecutive-error threshold so persistent async
// GPU faults cannot loop recreate -> SHOWN -> 8 errors -> recreate forever.
static const uint32_t kHuiRecoveryHealthyFrames = 16u;
static const uint64_t kHuiRecoveryHealthyNs = 250ull * 1000000ull;

static inline uint64_t hui_now_mono_ns(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static inline void hui_pixel_size(CGSize bounds_pt, CGFloat scale, uint32_t *out_w, uint32_t *out_h) {
    CGFloat s = scale > 0.0 ? scale : 1.0;
    long w = llround(bounds_pt.width * s);
    long h = llround(bounds_pt.height * s);
    *out_w = w > 0 ? (uint32_t)w : 0u;
    *out_h = h > 0 ? (uint32_t)h : 0u;
}

typedef struct {
    uint32_t *data;
    uint64_t words;
    uint64_t cap;
} HuiWordBuf;

static bool hui_wordbuf_copy(HuiWordBuf *dst, const uint32_t *src, uint64_t words) {
    if (words == 0 || !src) {
        dst->words = 0;
        return true;
    }
    if (words > dst->cap) {
        uint64_t ncap = words < 256u ? 256u : words;
        uint32_t *p = (uint32_t *)realloc(dst->data, (size_t)ncap * sizeof(uint32_t));
        if (!p) return false;
        dst->data = p;
        dst->cap = ncap;
    }
    memcpy(dst->data, src, (size_t)words * sizeof(uint32_t));
    dst->words = words;
    return true;
}

static void hui_wordbuf_free(HuiWordBuf *b) {
    free(b->data);
    b->data = NULL;
    b->words = 0;
    b->cap = 0;
}

@interface HuiDisplayLinkProxy : NSObject
@property (nonatomic, weak) HuiIOSSurfaceView *target;
- (void)onDisplayTick:(CADisplayLink *)link;
@end

@interface HuiWeakViewBox : NSObject
@property (nonatomic, weak) HuiIOSSurfaceView *view;
@end
@implementation HuiWeakViewBox
@end

@interface HuiIOSSurfaceView ()
- (void)handleDisplayTick:(CADisplayLink *)link;
- (void)drainPendingPresentOnMain;
- (void)syncDisplayLinkStateOnMain;
@end

@implementation HuiDisplayLinkProxy
- (void)onDisplayTick:(CADisplayLink *)link {
    [self.target handleDisplayTick:link];
}
@end

typedef struct HuiIOSRenderState {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_cond_t done_cv;
    pthread_t thread;
    bool thread_started;
    bool shutdown;

    // Weak holder created on main thread so render thread safely reads weak view without UB during dealloc.
    void *weak_box;       // CFRetained HuiWeakViewBox*
    void *retained_layer; // CFRetained CAMetalLayer* (never call -[UIView layer] on render thread)
    uint8_t *metallib;
    uint64_t metallib_len;

    // Geometry in exact pixels (updated on main layout/trait changes, consumed on render thread).
    uint32_t target_w_px;
    uint32_t target_h_px;
    uint32_t applied_w_px;
    uint32_t applied_h_px;
    float current_scale;
    bool size_dirty;

    // Lifecycle & command flags.
    bool has_window;
    bool active;
    bool backgrounded;
    bool attached;
    bool want_detach;
    bool want_attach;
    bool stopped_until_foreground;
    bool failure_reported;
    bool recovery_attempted;
    uint32_t healthy_frames_since_recovery;
    uint64_t recovery_start_ns;
    bool transaction_sync;
    bool lost_pending;
    bool tick_due;
    bool retry_next_tick;
    bool needs_redraw;
    uint64_t detach_gen;
    uint64_t detach_done_gen;

    // Latest-frame-wins async mailbox (producer writes without blocking).
    HuiWordBuf pending_instances;
    float pending_vp_w;
    float pending_vp_h;
    float pending_scale;
    uint32_t pending_bg_rgba;
    uint64_t pending_seq;
    bool pending_has_frame;
    void *pending_tx_block; // Block_copy'd HuiIOSTransactionBlock

    // Dedicated synchronous-present slot (never overwritten by async postInstances).
    HuiWordBuf sync_req_instances;
    float sync_req_vp_w;
    float sync_req_vp_h;
    float sync_req_scale;
    uint32_t sync_req_bg_rgba;
    uint64_t sync_req_seq;
    bool sync_req_pending;
    bool sync_req_done;
    uint64_t sync_req_result_seq;
    void *sync_req_drawable; // CFRetained id<CAMetalDrawable> for sync caller only

    // Retained last-good frame + stores so redraw-on-attach / lost / FAILED recovery work without resend.
    HuiWordBuf last_instances;
    float last_vp_w;
    float last_vp_h;
    float last_scale;
    uint32_t last_bg_rgba;
    uint64_t last_seq;
    bool has_last_frame;
    void *last_tx_block; // Unshown block for last_seq; preserved across NOT_SHOWN/detach until first shown or replaced

    HuiWordBuf outlines_store;
    bool outlines_dirty;
    HuiWordBuf images_store;
    bool images_dirty;
    bool images_replaced;

    // Single-slot handoff of a retained CAMetalDrawable from render thread to main thread CATransaction.
    void *ready_drawable; // CFRetained id<CAMetalDrawable> from hui_metal_take_pending_drawable
    void *ready_tx_block; // Block_copy'd HuiIOSTransactionBlock paired with ready_seq
    uint64_t ready_seq;

    uint64_t next_seq;
} HuiIOSRenderState;

static void hui_ios_on_lost_cb(void *ctx) {
    HuiIOSRenderState *st = (HuiIOSRenderState *)ctx;
    if (!st) return;
    pthread_mutex_lock(&st->mu);
    st->lost_pending = true;
    st->healthy_frames_since_recovery = 0;
    st->recovery_start_ns = hui_now_mono_ns();
    pthread_cond_signal(&st->cv);
    pthread_mutex_unlock(&st->mu);
}

// Drop ready_drawable on detach / window-removal / teardown.
// If preserve_unshown_block is true and ready_tx_block belongs to last_seq with no newer pending frame,
// move it back to last_tx_block so it runs when that frame is first shown after returning to foreground.
static void hui_drop_ready_drawable_locked(HuiIOSRenderState *st, bool preserve_unshown_block) {
    if (st->ready_drawable) {
        CFRelease(st->ready_drawable);
        st->ready_drawable = NULL;
    }
    if (st->ready_tx_block) {
        if (preserve_unshown_block && !st->pending_has_frame &&
            st->has_last_frame && st->ready_seq == st->last_seq && !st->last_tx_block) {
            st->last_tx_block = st->ready_tx_block;
            st->ready_tx_block = NULL;
        } else {
            CFRelease(st->ready_tx_block);
            st->ready_tx_block = NULL;
        }
    }
    st->ready_seq = 0;
}

static HuiMetalSurface hui_make_surface(HuiIOSRenderState *st) {
    HuiMetalSurface s;
    memset(&s, 0, sizeof(s));
    s.layer = st->retained_layer;
    s.on_lost = hui_ios_on_lost_cb;
    s.ctx = st;
    s.transaction_present = true;
    s.display_sync_enabled = NULL;
    return s;
}

static bool hui_upload_stores_on_render(HuiMetal *gpu, HuiIOSRenderState *st, bool force_all) {
    HuiWordBuf outlines = {0};
    HuiWordBuf images = {0};
    bool send_outlines = false;
    bool send_images = false;
    bool replaced = false;

    pthread_mutex_lock(&st->mu);
    if ((force_all || st->outlines_dirty) && st->outlines_store.words > 0) {
        send_outlines = hui_wordbuf_copy(&outlines, st->outlines_store.data, st->outlines_store.words);
        st->outlines_dirty = false;
    }
    if ((force_all || st->images_dirty) && st->images_store.words > 0) {
        send_images = hui_wordbuf_copy(&images, st->images_store.data, st->images_store.words);
        replaced = force_all ? true : st->images_replaced;
        st->images_dirty = false;
        st->images_replaced = false;
    }
    pthread_mutex_unlock(&st->mu);

    bool ok = true;
    if (send_outlines && outlines.words > 0) {
        if (hui_metal_upload_outlines(gpu, outlines.data, outlines.words) != 0) ok = false;
    }
    if (ok && send_images && images.words > 0) {
        if (hui_metal_upload_images(gpu, images.data, images.words, replaced ? 1u : 0u) != 0) ok = false;
    }
    hui_wordbuf_free(&outlines);
    hui_wordbuf_free(&images);
    return ok;
}

static void hui_notify_main_display_link(HuiIOSRenderState *st) {
    HuiWeakViewBox *box = (__bridge HuiWeakViewBox *)st->weak_box;
    dispatch_async(dispatch_get_main_queue(), ^{
        [box.view syncDisplayLinkStateOnMain];
    });
}

static void hui_notify_main_failure_once(HuiIOSRenderState *st) {
    bool notify = false;
    pthread_mutex_lock(&st->mu);
    st->stopped_until_foreground = true;
    if (st->sync_req_drawable) {
        CFRelease(st->sync_req_drawable);
        st->sync_req_drawable = NULL;
    }
    if (!st->failure_reported) {
        st->failure_reported = true;
        notify = true;
    }
    pthread_cond_broadcast(&st->done_cv);
    pthread_mutex_unlock(&st->mu);

    HuiWeakViewBox *box = (__bridge HuiWeakViewBox *)st->weak_box;
    dispatch_async(dispatch_get_main_queue(), ^{
        HuiIOSSurfaceView *v = box.view;
        if (!v) return;
        [v syncDisplayLinkStateOnMain];
        if (notify && v.onFailure) {
            v.onFailure();
        }
    });
}

static void *hui_render_thread_main(void *arg) {
    HuiIOSRenderState *st = (HuiIOSRenderState *)arg;
    pthread_setname_np("hirsel.ios.metal");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    HuiMetal *gpu = NULL;
    HuiWordBuf draw_buf = {0};

    for (;;) {
        @autoreleasepool {
            bool do_shutdown = false;
            bool do_detach = false;
            bool do_attach = false;
            bool do_lost = false;
            bool is_sync = false;
            uint32_t req_w = 0, req_h = 0;
            float vp_w = 0, vp_h = 0, scale = 1.0f;
            uint32_t bg_rgba = 0;
            uint64_t frame_seq = 0;

            pthread_mutex_lock(&st->mu);
            for (;;) {
                if (st->shutdown) { do_shutdown = true; break; }
                if (st->want_detach) { do_detach = true; break; }
                if (st->want_attach && !st->backgrounded && st->has_window && !st->stopped_until_foreground) {
                    do_attach = true;
                    break;
                }
                if (st->lost_pending) { do_lost = true; break; }

                bool can_draw = !st->backgrounded && st->active && st->has_window &&
                                !st->stopped_until_foreground &&
                                st->target_w_px > 0 && st->target_h_px > 0;
                bool has_work = st->sync_req_pending ||
                                (st->pending_has_frame && st->tick_due) ||
                                ((st->needs_redraw || st->retry_next_tick) && st->has_last_frame && st->tick_due);
                if (can_draw && has_work) {
                    break;
                }
                pthread_cond_wait(&st->cv, &st->mu);
            }

            if (do_shutdown) {
                pthread_cond_broadcast(&st->done_cv);
                pthread_mutex_unlock(&st->mu);
                break;
            }

            if (do_detach) {
                st->want_detach = false;
                st->attached = false;
                st->tick_due = false;
                st->retry_next_tick = false;
                // Keep pending_tx_block (pending frame hasn't drawn yet) and preserve any
                // unpresented ready_tx_block back onto last_tx_block for foreground redraw.
                hui_drop_ready_drawable_locked(st, true);
                if (st->sync_req_drawable) {
                    CFRelease(st->sync_req_drawable);
                    st->sync_req_drawable = NULL;
                }
                st->sync_req_pending = false;
                uint64_t gen = st->detach_gen;
                pthread_mutex_unlock(&st->mu);

                if (gpu) {
                    hui_metal_detach(gpu);
                }
                pthread_mutex_lock(&st->mu);
                st->detach_done_gen = gen;
                pthread_cond_broadcast(&st->done_cv);
                pthread_mutex_unlock(&st->mu);
                continue;
            }

            if (do_attach) {
                st->want_attach = false;
                req_w = st->target_w_px;
                req_h = st->target_h_px;
                pthread_mutex_unlock(&st->mu);

                bool ok = false;
                bool recreated = false;
                HuiMetalSurface surf = hui_make_surface(st);
                if (!gpu) {
                    gpu = hui_metal_create(surf, st->metallib, st->metallib_len);
                    ok = (gpu != NULL);
                    recreated = ok;
                } else {
                    int32_t rc = hui_metal_attach(gpu, surf);
                    if (rc == 0) {
                        ok = true;
                    } else {
                        hui_metal_destroy(gpu);
                        gpu = hui_metal_create(surf, st->metallib, st->metallib_len);
                        ok = (gpu != NULL);
                        recreated = ok;
                    }
                }
                if (ok && req_w > 0 && req_h > 0) {
                    if (hui_metal_resize(gpu, req_w, req_h) != 0) ok = false;
                }
                if (ok && recreated) {
                    if (!hui_upload_stores_on_render(gpu, st, true)) ok = false;
                }

                pthread_mutex_lock(&st->mu);
                if (ok) {
                    st->attached = true;
                    st->applied_w_px = req_w;
                    st->applied_h_px = req_h;
                    st->size_dirty = false;
                    if (st->has_last_frame || st->pending_has_frame) {
                        st->needs_redraw = true;
                    }
                } else {
                    if (gpu) { hui_metal_destroy(gpu); gpu = NULL; }
                    st->attached = false;
                }
                pthread_mutex_unlock(&st->mu);

                if (ok) {
                    hui_notify_main_display_link(st);
                } else {
                    hui_notify_main_failure_once(st);
                }
                continue;
            }

            if (do_lost) {
                st->lost_pending = false;
                pthread_mutex_unlock(&st->mu);

                if (gpu) {
                    uint32_t lost = hui_metal_take_lost(gpu);
                    if (lost > 0) {
                        pthread_mutex_lock(&st->mu);
                        st->healthy_frames_since_recovery = 0;
                        st->recovery_start_ns = hui_now_mono_ns();
                        if (st->has_last_frame && !st->backgrounded && st->attached && !st->stopped_until_foreground) {
                            st->needs_redraw = true;
                            st->retry_next_tick = true;
                        }
                        pthread_mutex_unlock(&st->mu);
                        hui_notify_main_display_link(st);
                    }
                }
                continue;
            }

            // Prepare draw frame under lock.
            if (st->sync_req_pending) {
                is_sync = true;
                st->sync_req_pending = false;
                hui_wordbuf_copy(&draw_buf, st->sync_req_instances.data, st->sync_req_instances.words);
                vp_w = st->sync_req_vp_w;
                vp_h = st->sync_req_vp_h;
                scale = st->sync_req_scale;
                bg_rgba = st->sync_req_bg_rgba;
                frame_seq = st->sync_req_seq;
            } else {
                st->tick_due = false;
                st->retry_next_tick = false;
                st->needs_redraw = false;

                if (st->pending_has_frame) {
                    hui_wordbuf_copy(&draw_buf, st->pending_instances.data, st->pending_instances.words);
                    vp_w = st->pending_vp_w;
                    vp_h = st->pending_vp_h;
                    scale = st->pending_scale;
                    bg_rgba = st->pending_bg_rgba;
                    frame_seq = st->pending_seq;
                    st->pending_has_frame = false;

                    // Newer posted frame replaces any unshown previous frame and its block.
                    if (st->last_tx_block) {
                        CFRelease(st->last_tx_block);
                    }
                    st->last_tx_block = st->pending_tx_block;
                    st->pending_tx_block = NULL;

                    hui_wordbuf_copy(&st->last_instances, draw_buf.data, draw_buf.words);
                    st->last_vp_w = vp_w;
                    st->last_vp_h = vp_h;
                    st->last_scale = scale;
                    st->last_bg_rgba = bg_rgba;
                    st->last_seq = frame_seq;
                    st->has_last_frame = true;
                } else {
                    hui_wordbuf_copy(&draw_buf, st->last_instances.data, st->last_instances.words);
                    vp_w = st->last_vp_w;
                    vp_h = st->last_vp_h;
                    scale = st->last_scale;
                    bg_rgba = st->last_bg_rgba;
                    frame_seq = st->last_seq;
                }
            }

            req_w = st->target_w_px;
            req_h = st->target_h_px;
            bool need_resize = st->size_dirty || (req_w != st->applied_w_px) || (req_h != st->applied_h_px);
            bool need_create = (gpu == NULL);
            bool need_attach = (gpu != NULL && !st->attached);
            pthread_mutex_unlock(&st->mu);

            int32_t rc = HUI_METAL_FAILED;
            bool created_now = false;

            if (need_create) {
                gpu = hui_metal_create(hui_make_surface(st), st->metallib, st->metallib_len);
                if (gpu) {
                    created_now = true;
                    need_resize = true;
                    pthread_mutex_lock(&st->mu);
                    st->attached = true;
                    pthread_mutex_unlock(&st->mu);
                }
            } else if (need_attach) {
                if (hui_metal_attach(gpu, hui_make_surface(st)) == 0) {
                    need_resize = true;
                    pthread_mutex_lock(&st->mu);
                    st->attached = true;
                    pthread_mutex_unlock(&st->mu);
                } else {
                    hui_metal_destroy(gpu);
                    gpu = hui_metal_create(hui_make_surface(st), st->metallib, st->metallib_len);
                    if (gpu) {
                        created_now = true;
                        need_resize = true;
                        pthread_mutex_lock(&st->mu);
                        st->attached = true;
                        pthread_mutex_unlock(&st->mu);
                    }
                }
            }

            bool pre_ok = (gpu != NULL);
            if (pre_ok && need_resize && req_w > 0 && req_h > 0) {
                if (hui_metal_resize(gpu, req_w, req_h) == 0) {
                    pthread_mutex_lock(&st->mu);
                    st->applied_w_px = req_w;
                    st->applied_h_px = req_h;
                    st->size_dirty = false;
                    pthread_mutex_unlock(&st->mu);
                } else {
                    pre_ok = false;
                }
            }
            if (pre_ok) {
                pre_ok = hui_upload_stores_on_render(gpu, st, created_now);
            }

            if (pre_ok) {
                rc = hui_metal_submit_frame(gpu, draw_buf.data, draw_buf.words, vp_w, vp_h, scale, bg_rgba);
            }

            // On HUI_METAL_FAILED: detach+attach cannot clear persistent GPU errors.
            // Destroy, create one replacement renderer for the same layer, resize,
            // re-upload both stores, and retry once. Allow another replacement only
            // after the replacement has drawn cleanly without lost frames for a window.
            if (rc == HUI_METAL_FAILED) {
                bool can_recover = false;
                pthread_mutex_lock(&st->mu);
                if (!st->recovery_attempted && !st->backgrounded) {
                    st->recovery_attempted = true;
                    st->healthy_frames_since_recovery = 0;
                    st->recovery_start_ns = hui_now_mono_ns();
                    can_recover = true;
                }
                pthread_mutex_unlock(&st->mu);

                if (can_recover) {
                    if (gpu) { hui_metal_destroy(gpu); gpu = NULL; }
                    gpu = hui_metal_create(hui_make_surface(st), st->metallib, st->metallib_len);
                    bool rec_ok = (gpu != NULL);
                    if (rec_ok && req_w > 0 && req_h > 0) {
                        rec_ok = (hui_metal_resize(gpu, req_w, req_h) == 0);
                    }
                    if (rec_ok) {
                        rec_ok = hui_upload_stores_on_render(gpu, st, true);
                    }
                    if (rec_ok) {
                        pthread_mutex_lock(&st->mu);
                        st->attached = true;
                        st->applied_w_px = req_w;
                        st->applied_h_px = req_h;
                        st->size_dirty = false;
                        pthread_mutex_unlock(&st->mu);
                        rc = hui_metal_submit_frame(gpu, draw_buf.data, draw_buf.words, vp_w, vp_h, scale, bg_rgba);
                    } else {
                        if (gpu) { hui_metal_destroy(gpu); gpu = NULL; }
                        rc = HUI_METAL_FAILED;
                    }
                }
            }

            void *taken = (gpu && rc == HUI_METAL_SHOWN) ? hui_metal_take_pending_drawable(gpu) : NULL;

            bool dispatch_present = false;
            bool trigger_failure = false;
            bool schedule_retry = false;
            bool notify_shown = false;
            void *main_tx_block = NULL;

            pthread_mutex_lock(&st->mu);
            if (rc == HUI_METAL_SHOWN) {
                if (st->recovery_attempted && !st->lost_pending) {
                    st->healthy_frames_since_recovery++;
                    if (st->healthy_frames_since_recovery >= kHuiRecoveryHealthyFrames &&
                        (hui_now_mono_ns() - st->recovery_start_ns) >= kHuiRecoveryHealthyNs) {
                        st->recovery_attempted = false;
                    }
                }

                if (is_sync) {
                    // Record this sync frame as the latest good frame if it succeeded.
                    if (st->last_tx_block) {
                        CFRelease(st->last_tx_block);
                        st->last_tx_block = NULL;
                    }
                    hui_wordbuf_copy(&st->last_instances, draw_buf.data, draw_buf.words);
                    st->last_vp_w = vp_w;
                    st->last_vp_h = vp_h;
                    st->last_scale = scale;
                    st->last_bg_rgba = bg_rgba;
                    st->last_seq = frame_seq;
                    st->has_last_frame = true;

                    // Newer sync frame supersedes any older undrained async drawable/block.
                    hui_drop_ready_drawable_locked(st, false);

                    // Drop any older pending posted frame (and its block) that has not been
                    // picked up yet; keep a pending frame that is newer than this sync frame.
                    if (st->pending_has_frame && st->pending_seq < frame_seq) {
                        st->pending_has_frame = false;
                        if (st->pending_tx_block) {
                            CFRelease(st->pending_tx_block);
                            st->pending_tx_block = NULL;
                        }
                    }
                    // Clear leftover retry/redraw flags so they cannot bring back an older frame
                    // or trigger a redundant draw; keep needs_redraw only if a resize arrived
                    // concurrently while this sync frame was submitting.
                    st->retry_next_tick = false;
                    st->needs_redraw = st->size_dirty;
                    if (!st->pending_has_frame && !st->needs_redraw) {
                        st->tick_due = false;
                    }

                    if (st->sync_req_drawable) {
                        CFRelease(st->sync_req_drawable);
                        st->sync_req_drawable = NULL;
                    }
                    if (taken) {
                        if (st->backgrounded || st->want_detach || !st->attached) {
                            CFRelease(taken);
                        } else {
                            st->sync_req_drawable = taken;
                        }
                    }
                    st->sync_req_result_seq = frame_seq;
                    st->sync_req_done = true;
                    pthread_cond_broadcast(&st->done_cv);
                } else if (taken) {
                    if (st->backgrounded || st->want_detach || !st->attached) {
                        // Drawable was not shown; keep last_tx_block intact for foreground redraw.
                        CFRelease(taken);
                    } else {
                        // Preserve ready_tx_block if this is a redraw of the SAME frame_seq replacing
                        // an undrained ready_drawable (e.g. resize or on_lost before main drained).
                        void *preserved_blk = NULL;
                        if (st->ready_drawable) {
                            CFRelease(st->ready_drawable);
                            st->ready_drawable = NULL;
                        }
                        if (st->ready_tx_block) {
                            if (st->ready_seq == frame_seq) {
                                preserved_blk = st->ready_tx_block;
                                st->ready_tx_block = NULL;
                            } else {
                                CFRelease(st->ready_tx_block);
                                st->ready_tx_block = NULL;
                            }
                        }

                        void *blk = preserved_blk;
                        if (!blk && frame_seq == st->last_seq && st->last_tx_block) {
                            blk = st->last_tx_block;
                            st->last_tx_block = NULL;
                        }
                        st->ready_drawable = taken;
                        st->ready_tx_block = blk;
                        st->ready_seq = frame_seq;
                        dispatch_present = true;
                    }
                } else {
                    // Transaction sync OFF: frame was presented by Metal directly.
                    // Still run its paired block once on the main thread if present.
                    if (frame_seq == st->last_seq && st->last_tx_block) {
                        main_tx_block = st->last_tx_block;
                        st->last_tx_block = NULL;
                    }
                    notify_shown = true;
                }
            } else if (rc == HUI_METAL_NOT_SHOWN) {
                if (is_sync) {
                    // Do NOT touch ready_drawable or ready_tx_block (they belong to an older async frame).
                    if (st->sync_req_drawable) {
                        CFRelease(st->sync_req_drawable);
                        st->sync_req_drawable = NULL;
                    }
                    st->sync_req_result_seq = frame_seq;
                    st->sync_req_done = true;
                    pthread_cond_broadcast(&st->done_cv);
                } else if (st->attached && !st->backgrounded && st->active && !st->want_detach) {
                    // Keep last_tx_block intact so the retry runs it when this frame is first shown.
                    st->retry_next_tick = true;
                    schedule_retry = true;
                }
            } else {
                st->attached = false;
                st->stopped_until_foreground = true;
                if (is_sync) {
                    if (st->sync_req_drawable) {
                        CFRelease(st->sync_req_drawable);
                        st->sync_req_drawable = NULL;
                    }
                    st->sync_req_result_seq = frame_seq;
                    st->sync_req_done = true;
                }
                pthread_cond_broadcast(&st->done_cv);
                trigger_failure = true;
            }
            pthread_mutex_unlock(&st->mu);

            if (trigger_failure) {
                if (gpu) { hui_metal_destroy(gpu); gpu = NULL; }
                hui_notify_main_failure_once(st);
            } else if (dispatch_present) {
                HuiWeakViewBox *box = (__bridge HuiWeakViewBox *)st->weak_box;
                dispatch_async(dispatch_get_main_queue(), ^{
                    [box.view drainPendingPresentOnMain];
                });
            } else if (schedule_retry) {
                hui_notify_main_display_link(st);
            } else if (notify_shown) {
                HuiWeakViewBox *box = (__bridge HuiWeakViewBox *)st->weak_box;
                HuiIOSTransactionBlock commitBlock = main_tx_block
                    ? (__bridge_transfer HuiIOSTransactionBlock)main_tx_block : nil;
                dispatch_async(dispatch_get_main_queue(), ^{
                    HuiIOSSurfaceView *v = box.view;
                    if (!v) return;
                    if (commitBlock) {
                        [CATransaction begin];
                        [CATransaction setDisableActions:YES];
                        commitBlock();
                        [CATransaction commit];
                    }
                    if (v.onFrameShown) v.onFrameShown(frame_seq);
                });
            }
        }
    }

    @autoreleasepool {
        if (gpu) {
            hui_metal_destroy(gpu);
            gpu = NULL;
        }
    }
    hui_wordbuf_free(&draw_buf);
    return NULL;
}

@implementation HuiIOSSurfaceView {
    HuiIOSRenderState *_st;
    CADisplayLink *_displayLink;
    HuiDisplayLinkProxy *_displayLinkProxy;
    int _idleTicks;
    BOOL _invalidated;
}

+ (Class)layerClass {
    return CAMetalLayer.class;
}

- (CAMetalLayer *)metalLayer {
    return (CAMetalLayer *)self.layer;
}

- (instancetype)initWithFrame:(CGRect)frame {
    return [self initWithFrame:frame metallib:NULL metallibLen:0];
}

- (instancetype)initWithFrame:(CGRect)frame
                     metallib:(nullable const uint8_t *)metallib
                  metallibLen:(uint64_t)metallibLen {
    self = [super initWithFrame:frame];
    if (!self) return nil;

    self.opaque = YES;
    self.backgroundColor = [UIColor blackColor];

    CAMetalLayer *ml = self.metalLayer;
    ml.device = MTLCreateSystemDefaultDevice();
    ml.pixelFormat = MTLPixelFormatBGRA8Unorm;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    if (cs) {
        ml.colorspace = cs;
        CGColorSpaceRelease(cs);
    }
    ml.framebufferOnly = NO;
    ml.opaque = YES;
    ml.presentsWithTransaction = NO;

    _st = (HuiIOSRenderState *)calloc(1, sizeof(HuiIOSRenderState));
    pthread_mutex_init(&_st->mu, NULL);
    pthread_cond_init(&_st->cv, NULL);
    pthread_cond_init(&_st->done_cv, NULL);
    HuiWeakViewBox *box = [HuiWeakViewBox new];
    box.view = self;
    _st->weak_box = (__bridge_retained void *)box;
    _st->retained_layer = (__bridge_retained void *)ml;
    _st->active = true;
    _st->backgrounded = false;
    _st->current_scale = 1.0f;

    if (metallib && metallibLen > 0) {
        _st->metallib = (uint8_t *)malloc((size_t)metallibLen);
        if (_st->metallib) {
            memcpy(_st->metallib, metallib, (size_t)metallibLen);
            _st->metallib_len = metallibLen;
        }
    }

    if (@available(iOS 17.0, *)) {
        __weak typeof(self) weakSelf = self;
        [self registerForTraitChanges:@[UITraitDisplayScale.class]
                          withHandler:^(__kindof id<UITraitEnvironment> traitEnvironment,
                                        UITraitCollection *previousCollection) {
            (void)traitEnvironment; (void)previousCollection;
            [weakSelf setNeedsLayout];
            [weakSelf updateGeometryOnMain];
        }];
    }

    _st->thread_started = (pthread_create(&_st->thread, NULL, hui_render_thread_main, _st) == 0);
    return self;
}

- (void)dealloc {
    [self invalidate];
    if (_st) {
        hui_wordbuf_free(&_st->pending_instances);
        hui_wordbuf_free(&_st->sync_req_instances);
        hui_wordbuf_free(&_st->last_instances);
        hui_wordbuf_free(&_st->outlines_store);
        hui_wordbuf_free(&_st->images_store);
        if (_st->pending_tx_block) { CFRelease(_st->pending_tx_block); _st->pending_tx_block = NULL; }
        if (_st->last_tx_block) { CFRelease(_st->last_tx_block); _st->last_tx_block = NULL; }
        if (_st->ready_drawable) { CFRelease(_st->ready_drawable); _st->ready_drawable = NULL; }
        if (_st->ready_tx_block) { CFRelease(_st->ready_tx_block); _st->ready_tx_block = NULL; }
        if (_st->sync_req_drawable) { CFRelease(_st->sync_req_drawable); _st->sync_req_drawable = NULL; }
        if (_st->retained_layer) { CFRelease(_st->retained_layer); _st->retained_layer = NULL; }
        if (_st->weak_box) { CFRelease(_st->weak_box); _st->weak_box = NULL; }
        free(_st->metallib);
        pthread_cond_destroy(&_st->done_cv);
        pthread_cond_destroy(&_st->cv);
        pthread_mutex_destroy(&_st->mu);
        free(_st);
        _st = NULL;
    }
}

- (void)invalidate {
    if (_invalidated) return;
    _invalidated = YES;

    if ([NSThread isMainThread]) {
        [self stopDisplayLinkOnMain];
    } else {
        dispatch_sync(dispatch_get_main_queue(), ^{
            [self stopDisplayLinkOnMain];
        });
    }

    if (_st) {
        pthread_mutex_lock(&_st->mu);
        _st->shutdown = true;
        hui_drop_ready_drawable_locked(_st, false);
        if (_st->pending_tx_block) { CFRelease(_st->pending_tx_block); _st->pending_tx_block = NULL; }
        if (_st->last_tx_block) { CFRelease(_st->last_tx_block); _st->last_tx_block = NULL; }
        if (_st->sync_req_drawable) { CFRelease(_st->sync_req_drawable); _st->sync_req_drawable = NULL; }
        pthread_cond_broadcast(&_st->cv);
        pthread_cond_broadcast(&_st->done_cv);
        bool joined = _st->thread_started;
        _st->thread_started = false;
        pthread_mutex_unlock(&_st->mu);

        if (joined) {
            pthread_join(_st->thread, NULL);
        }
    }
}

- (uint32_t)drawableWidthPx {
    pthread_mutex_lock(&_st->mu);
    uint32_t v = _st->target_w_px;
    pthread_mutex_unlock(&_st->mu);
    return v;
}

- (uint32_t)drawableHeightPx {
    pthread_mutex_lock(&_st->mu);
    uint32_t v = _st->target_h_px;
    pthread_mutex_unlock(&_st->mu);
    return v;
}

- (CGFloat)displayScale {
    CGFloat s = self.traitCollection.displayScale;
    return s > 0.0 ? s : 1.0;
}

- (BOOL)isAttached {
    pthread_mutex_lock(&_st->mu);
    BOOL v = _st->attached ? YES : NO;
    pthread_mutex_unlock(&_st->mu);
    return v;
}

- (BOOL)isBackgrounded {
    pthread_mutex_lock(&_st->mu);
    BOOL v = _st->backgrounded ? YES : NO;
    pthread_mutex_unlock(&_st->mu);
    return v;
}

- (void)updateGeometryOnMain {
    if (_invalidated || !_st) return;
    CGFloat scale = self.traitCollection.displayScale;
    if (scale <= 0.0) scale = 1.0;
    uint32_t w_px = 0, h_px = 0;
    hui_pixel_size(self.bounds.size, scale, &w_px, &h_px);
    if (self.metalLayer.contentsScale != scale) {
        self.metalLayer.contentsScale = scale;
    }

    bool changed = false;
    pthread_mutex_lock(&_st->mu);
    if (w_px != _st->target_w_px || h_px != _st->target_h_px || fabsf((float)scale - _st->current_scale) > 1e-4f) {
        _st->target_w_px = w_px;
        _st->target_h_px = h_px;
        _st->current_scale = (float)scale;
        _st->size_dirty = true;
        if (_st->has_last_frame || _st->pending_has_frame) {
            _st->needs_redraw = true;
        }
        changed = true;
        pthread_cond_signal(&_st->cv);
    }
    pthread_mutex_unlock(&_st->mu);

    if (changed) {
        [self syncDisplayLinkStateOnMain];
    }
}

- (void)layoutSubviews {
    [super layoutSubviews];
    [self updateGeometryOnMain];
}

- (void)didMoveToWindow {
    [super didMoveToWindow];
    if (_invalidated || !_st) return;
    BOOL hasWin = (self.window != nil);

    pthread_mutex_lock(&_st->mu);
    _st->has_window = hasWin ? true : false;
    if (!hasWin) {
        hui_drop_ready_drawable_locked(_st, true);
        pthread_cond_broadcast(&_st->done_cv);
    } else if (_st->has_last_frame || _st->pending_has_frame) {
        _st->needs_redraw = true;
    }
    pthread_cond_signal(&_st->cv);
    pthread_mutex_unlock(&_st->mu);

    if (hasWin) {
        [self updateGeometryOnMain];
    }
    [self syncDisplayLinkStateOnMain];
}

- (void)ensureDisplayLinkOnMain {
    if (_displayLink || _invalidated) return;
    _displayLinkProxy = [HuiDisplayLinkProxy new];
    _displayLinkProxy.target = self;
    _displayLink = [CADisplayLink displayLinkWithTarget:_displayLinkProxy selector:@selector(onDisplayTick:)];
    _displayLink.preferredFrameRateRange = CAFrameRateRangeMake(60, 120, 120);
    _displayLink.paused = YES;
    [_displayLink addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)stopDisplayLinkOnMain {
    if (_displayLink) {
        [_displayLink invalidate];
        _displayLink = nil;
    }
    _displayLinkProxy = nil;
}

- (void)syncDisplayLinkStateOnMain {
    if (_invalidated || !_st) {
        [self stopDisplayLinkOnMain];
        return;
    }
    bool should_run = false;
    pthread_mutex_lock(&_st->mu);
    bool eligible = _st->has_window && _st->active && !_st->backgrounded &&
                    !_st->stopped_until_foreground && _st->target_w_px > 0 && _st->target_h_px > 0;
    bool work_due = _st->pending_has_frame || _st->retry_next_tick ||
                    (_st->needs_redraw && _st->has_last_frame);
    should_run = eligible && work_due;
    pthread_mutex_unlock(&_st->mu);

    if (should_run) {
        [self ensureDisplayLinkOnMain];
        _idleTicks = 0;
        _displayLink.paused = NO;
    } else if (_displayLink) {
        _displayLink.paused = YES;
    }
}

- (void)handleDisplayTick:(CADisplayLink *)link {
    (void)link;
    if (_invalidated || !_st) return;

    bool keep_running = false;
    pthread_mutex_lock(&_st->mu);
    bool eligible = _st->has_window && _st->active && !_st->backgrounded &&
                    !_st->stopped_until_foreground && _st->target_w_px > 0 && _st->target_h_px > 0;
    bool work_due = _st->pending_has_frame || _st->retry_next_tick ||
                    (_st->needs_redraw && _st->has_last_frame);
    if (eligible && work_due) {
        _st->tick_due = true;
        pthread_cond_signal(&_st->cv);
        keep_running = true;
    }
    pthread_mutex_unlock(&_st->mu);

    if (!keep_running && _displayLink) {
        if (!eligible || ++_idleTicks >= 2) {
            _displayLink.paused = YES;
        }
    } else {
        _idleTicks = 0;
    }
}

- (void)drainPendingPresentOnMain {
    if (_invalidated || !_st) return;

    void *d = NULL;
    void *blk = NULL;
    uint64_t seq = 0;
    bool drop = false;

    pthread_mutex_lock(&_st->mu);
    d = _st->ready_drawable;
    blk = _st->ready_tx_block;
    seq = _st->ready_seq;
    _st->ready_drawable = NULL;
    _st->ready_tx_block = NULL;
    _st->ready_seq = 0;
    drop = (_st->backgrounded || !_st->has_window || !_st->attached);
    if (d && drop && blk) {
        // Frame was not presented; keep its block for the foreground redraw unless replaced.
        if (!_st->pending_has_frame && _st->has_last_frame && seq == _st->last_seq && !_st->last_tx_block) {
            _st->last_tx_block = blk;
            blk = NULL;
        }
    }
    pthread_mutex_unlock(&_st->mu);

    if (d) {
        if (drop) {
            CFRelease(d);
            if (blk) CFRelease(blk);
        } else {
            HuiIOSTransactionBlock commitBlock = blk ? (__bridge_transfer HuiIOSTransactionBlock)blk : nil;
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            if (commitBlock) commitBlock();
            id<CAMetalDrawable> drawable = (__bridge_transfer id<CAMetalDrawable>)d;
            [drawable present];
            [CATransaction commit];

            if (self.onFrameShown) self.onFrameShown(seq);
        }
    } else if (blk) {
        CFRelease(blk);
    }
}

- (void)setTransactionSyncEnabled:(BOOL)enabled {
    if (_invalidated || !_st) return;
    self.metalLayer.presentsWithTransaction = enabled;
    pthread_mutex_lock(&_st->mu);
    _st->transaction_sync = enabled ? true : false;
    pthread_mutex_unlock(&_st->mu);
}

- (void)sceneWillResignActive {
    if (_invalidated || !_st) return;
    if (_displayLink) _displayLink.paused = YES;
    pthread_mutex_lock(&_st->mu);
    _st->active = false;
    _st->tick_due = false;
    pthread_cond_broadcast(&_st->done_cv);
    pthread_mutex_unlock(&_st->mu);
}

- (void)sceneDidEnterBackground {
    if (_invalidated || !_st) return;

    if (_displayLink) _displayLink.paused = YES;

    pthread_mutex_lock(&_st->mu);
    _st->active = false;
    _st->backgrounded = true;
    _st->want_attach = false;
    _st->want_detach = true;
    _st->tick_due = false;
    uint64_t gen = ++_st->detach_gen;
    pthread_cond_signal(&_st->cv);
    pthread_cond_broadcast(&_st->done_cv);
    while (_st->detach_done_gen < gen && !_st->shutdown && _st->thread_started) {
        pthread_cond_wait(&_st->done_cv, &_st->mu);
    }
    hui_drop_ready_drawable_locked(_st, true);
    pthread_mutex_unlock(&_st->mu);
}

- (void)sceneWillEnterForeground {
    if (_invalidated || !_st) return;
    [self updateGeometryOnMain];

    pthread_mutex_lock(&_st->mu);
    if (_st->backgrounded) {
        _st->backgrounded = false;
        _st->stopped_until_foreground = false;
        _st->failure_reported = false;
        _st->recovery_attempted = false;
        _st->healthy_frames_since_recovery = 0;
    }
    if (!_st->stopped_until_foreground) {
        if (!_st->attached) {
            _st->want_attach = true;
        }
        if (_st->has_last_frame || _st->pending_has_frame) {
            _st->needs_redraw = true;
        }
    }
    pthread_cond_signal(&_st->cv);
    pthread_mutex_unlock(&_st->mu);
}

- (void)sceneDidBecomeActive {
    if (_invalidated || !_st) return;
    [self updateGeometryOnMain];

    pthread_mutex_lock(&_st->mu);
    if (_st->backgrounded) {
        // Fallback if caller skipped sceneWillEnterForeground; clear failure latch once per bg->fg return.
        _st->backgrounded = false;
        _st->stopped_until_foreground = false;
        _st->failure_reported = false;
        _st->recovery_attempted = false;
        _st->healthy_frames_since_recovery = 0;
    }
    _st->active = true;
    if (!_st->stopped_until_foreground) {
        if (!_st->attached) {
            _st->want_attach = true;
        }
        if (_st->has_last_frame || _st->pending_has_frame) {
            _st->needs_redraw = true;
        }
    }
    pthread_cond_signal(&_st->cv);
    pthread_mutex_unlock(&_st->mu);

    [self syncDisplayLinkStateOnMain];
}

- (uint64_t)postInstances:(const uint32_t *)instances
             instanceWords:(uint64_t)instanceWords
                  outlines:(nullable const uint32_t *)outlines
              outlineWords:(uint64_t)outlineWords
                    images:(nullable const uint32_t *)images
                imageWords:(uint64_t)imageWords
             imagesReplaced:(BOOL)imagesReplaced
                  viewportW:(float)viewportW
                  viewportH:(float)viewportH
                      scale:(float)scale
                     bgRGBA:(uint32_t)bgRGBA {
    return [self postInstances:instances
                  instanceWords:instanceWords
                       outlines:outlines
                   outlineWords:outlineWords
                         images:images
                     imageWords:imageWords
                  imagesReplaced:imagesReplaced
                       viewportW:viewportW
                       viewportH:viewportH
                           scale:scale
                          bgRGBA:bgRGBA
              transactionCommit:nil];
}

- (uint64_t)postInstances:(const uint32_t *)instances
             instanceWords:(uint64_t)instanceWords
                  outlines:(nullable const uint32_t *)outlines
              outlineWords:(uint64_t)outlineWords
                    images:(nullable const uint32_t *)images
                imageWords:(uint64_t)imageWords
             imagesReplaced:(BOOL)imagesReplaced
                  viewportW:(float)viewportW
                  viewportH:(float)viewportH
                      scale:(float)scale
                     bgRGBA:(uint32_t)bgRGBA
         transactionCommit:(nullable HuiIOSTransactionBlock)transactionCommit {
    if (_invalidated || !_st) return 0;

    void *copied_blk = transactionCommit ? (__bridge_retained void *)[transactionCommit copy] : NULL;

    pthread_mutex_lock(&_st->mu);
    hui_wordbuf_copy(&_st->pending_instances, instances, instanceWords);
    if (outlines && outlineWords > 0) {
        hui_wordbuf_copy(&_st->outlines_store, outlines, outlineWords);
        _st->outlines_dirty = true;
    }
    if (images && imageWords > 0) {
        hui_wordbuf_copy(&_st->images_store, images, imageWords);
        _st->images_dirty = true;
        if (imagesReplaced) _st->images_replaced = true;
    }
    _st->pending_vp_w = viewportW;
    _st->pending_vp_h = viewportH;
    _st->pending_scale = scale > 0.0f ? scale : _st->current_scale;
    _st->pending_bg_rgba = bgRGBA;
    uint64_t seq = ++_st->next_seq;
    _st->pending_seq = seq;
    _st->pending_has_frame = true;
    if (_st->pending_tx_block) {
        CFRelease(_st->pending_tx_block);
    }
    _st->pending_tx_block = copied_blk;
    bool active_now = _st->has_window && _st->active && !_st->backgrounded && !_st->stopped_until_foreground;
    pthread_mutex_unlock(&_st->mu);

    if (active_now) {
        if ([NSThread isMainThread]) {
            [self syncDisplayLinkStateOnMain];
        } else {
            hui_notify_main_display_link(_st);
        }
    }
    return seq;
}

- (BOOL)presentSynchronouslyInCurrentTransactionWithInstances:(const uint32_t *)instances
                                                instanceWords:(uint64_t)instanceWords
                                                    viewportW:(float)viewportW
                                                    viewportH:(float)viewportH
                                                        scale:(float)scale
                                                       bgRGBA:(uint32_t)bgRGBA {
    if (_invalidated || !_st || !self.window) return NO;

    pthread_mutex_lock(&_st->mu);
    if (_st->backgrounded || !_st->active || _st->stopped_until_foreground ||
        !_st->has_window || _st->target_w_px == 0 || _st->target_h_px == 0) {
        pthread_mutex_unlock(&_st->mu);
        return NO;
    }
    if (_st->sync_req_drawable) {
        CFRelease(_st->sync_req_drawable);
        _st->sync_req_drawable = NULL;
    }
    hui_wordbuf_copy(&_st->sync_req_instances, instances, instanceWords);
    _st->sync_req_vp_w = viewportW;
    _st->sync_req_vp_h = viewportH;
    _st->sync_req_scale = scale > 0.0f ? scale : _st->current_scale;
    _st->sync_req_bg_rgba = bgRGBA;
    uint64_t seq = ++_st->next_seq;
    _st->sync_req_seq = seq;
    _st->sync_req_result_seq = 0;
    _st->sync_req_done = false;
    _st->sync_req_pending = true;
    pthread_cond_signal(&_st->cv);

    while (!_st->sync_req_done &&
           !_st->shutdown &&
           !_st->backgrounded &&
           !_st->want_detach &&
           !_st->stopped_until_foreground &&
           _st->active &&
           _st->has_window) {
        pthread_cond_wait(&_st->done_cv, &_st->mu);
    }

    _st->sync_req_pending = false;
    void *d = NULL;
    if (_st->sync_req_drawable) {
        bool ok = _st->sync_req_done && _st->sync_req_result_seq == seq &&
                  !_st->shutdown && !_st->backgrounded && !_st->want_detach && _st->attached;
        if (ok) {
            d = _st->sync_req_drawable;
        } else {
            CFRelease(_st->sync_req_drawable);
        }
        _st->sync_req_drawable = NULL;
    }
    pthread_mutex_unlock(&_st->mu);

    if (!d) return NO;

    id<CAMetalDrawable> drawable = (__bridge_transfer id<CAMetalDrawable>)d;
    [drawable present];
    if (self.onFrameShown) self.onFrameShown(seq);
    return YES;
}

@end
