// Protocol tests for linux_win.c over a real libwayland-server Unix socket:
// shared connection, async clipboard + MIME negotiation + SIGPIPE + limits, DnD offer cleanup,
// zwp_text_input_v3 done ordering + per-event payloads, XKB Compose locale/reset/repeat,
// and xdg_activation_v1 destruction.
//
//   cc -Wall -Wextra -Iui_host_linux/native/x86_64-unknown-linux-gnu -o out/win_test
//      ui_host_linux/native/win_test.c -lwayland-client -lwayland-server -lxkbcommon -lpthread
//   ./out/win_test

#include "linux_win.c"

#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>

struct wl_client;
struct wl_global;
struct wl_resource;
struct wl_event_loop;
typedef void (*wl_global_bind_func_t)(struct wl_client *client, void *data, uint32_t version, uint32_t id);
typedef void (*wl_resource_destroy_func_t)(struct wl_resource *resource);

extern struct wl_display *wl_display_create(void);
extern void wl_display_destroy(struct wl_display *display);
extern int wl_display_add_socket(struct wl_display *display, const char *name);
extern struct wl_event_loop *wl_display_get_event_loop(struct wl_display *display);
extern void wl_display_flush_clients(struct wl_display *display);
extern int wl_event_loop_get_fd(struct wl_event_loop *loop);
extern int wl_event_loop_dispatch(struct wl_event_loop *loop, int timeout);
extern struct wl_global *wl_global_create(
    struct wl_display *display, const struct wl_interface *interface, int version,
    void *data, wl_global_bind_func_t bind);
extern struct wl_resource *wl_resource_create(
    struct wl_client *client, const struct wl_interface *interface, int version, uint32_t id);
extern void wl_resource_destroy(struct wl_resource *resource);
extern void wl_resource_set_implementation(
    struct wl_resource *resource, const void *implementation, void *data,
    wl_resource_destroy_func_t destroy);
extern void *wl_resource_get_user_data(struct wl_resource *resource);
extern struct wl_client *wl_resource_get_client(struct wl_resource *resource);
extern void wl_resource_post_event(struct wl_resource *resource, uint32_t opcode, ...);

static int failures;
#define CHECK(cond) do { \
    if (!(cond)) { failures++; fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

// ---- Minimal real libwayland-server test compositor ----

typedef void (*SrvJobFn)(void *arg);

typedef struct {
    struct wl_display *display;
    pthread_t thread;
    int stop_pipe[2];
    char sock_name[96];

    pthread_mutex_t mu;
    pthread_cond_t cv;
    SrvJobFn job_fn;
    void *job_arg;
    int job_done;

    int client_connects;
    struct wl_resource *seat_res;
    struct wl_resource *kbd_res;
    struct wl_resource *data_dev_res;
    struct wl_resource *ti_res;
    struct wl_resource *last_surface;
    struct wl_resource *client_data_src;

    int activation_bound;
    int activation_destroyed;
    int dnd_offers_destroyed;
    int sel_offers_destroyed;

    char last_receive_mime[128];
    const uint8_t *ext_payload;
    size_t ext_payload_len;
    int ext_delay_ms;
    int ext_stream_over_limit;
    uint64_t ext_over_limit_bytes;
} TestServer;

static TestServer g_srv;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

typedef struct {
    int fd;
    const uint8_t *data;
    size_t len;
    int delay_ms;
    int over_limit;
    uint64_t over_bytes;
} WriterArg;

static void *ext_writer_thread(void *p) {
    WriterArg *a = (WriterArg *)p;
    if (a->delay_ms > 0) {
        struct pollfd dummy = { .fd = -1, .events = 0, .revents = 0 };
        poll(&dummy, 0, a->delay_ms);
    }
    if (a->over_limit) {
        uint8_t zeros[65536];
        memset(zeros, 'A', sizeof(zeros));
        uint64_t sent = 0;
        while (sent < a->over_bytes) {
            size_t chunk = (a->over_bytes - sent) > sizeof(zeros) ? sizeof(zeros) : (size_t)(a->over_bytes - sent);
            ssize_t w = write_nosigpipe(a->fd, zeros, chunk);
            if (w <= 0) break;
            sent += (uint64_t)w;
        }
    } else if (a->data && a->len > 0) {
        size_t off = 0;
        while (off < a->len) {
            ssize_t w = write_nosigpipe(a->fd, a->data + off, a->len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
    }
    close(a->fd);
    free(a);
    return NULL;
}

// wl_surface
static void srv_surf_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_surf_noop(void) {}
static void (*srv_surf_impl[])(void) = {
    (void (*)(void))srv_surf_destroy, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
};
static void srv_surf_frame(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *cb = wl_resource_create(c, &wl_callback_interface, 1, id);
    wl_resource_post_event(cb, 0u, 1u);
    wl_resource_destroy(cb);
}
static void srv_surf_commit(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void (*srv_surf_impl_real[])(void) = {
    (void (*)(void))srv_surf_destroy, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_frame, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_commit, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
};

// wl_compositor
static void srv_comp_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *s = wl_resource_create(c, &wl_surface_interface, 4, id);
    wl_resource_set_implementation(s, srv_surf_impl_real, NULL, NULL);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.last_surface = s;
    pthread_mutex_unlock(&g_srv.mu);
}
static void srv_comp_create_region(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static void (*srv_comp_impl[])(void) = {
    (void (*)(void))srv_comp_create_surface,
    (void (*)(void))srv_comp_create_region,
};
static void bind_compositor(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data;
    struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, (int)(v < 4u ? v : 4u), id);
    wl_resource_set_implementation(r, srv_comp_impl, NULL, NULL);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.client_connects++;
    pthread_mutex_unlock(&g_srv.mu);
}

// xdg_toplevel / xdg_surface / xdg_wm_base
static void srv_tl_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void (*srv_tl_impl[])(void) = {
    (void (*)(void))srv_tl_destroy, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
};
static void srv_xs_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_xs_get_tl(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    struct wl_resource *tl = wl_resource_create(c, &xdg_toplevel_iface, 1, id);
    wl_resource_set_implementation(tl, srv_tl_impl, NULL, NULL);
    struct wl_array empty = { 0, 0, NULL };
    wl_resource_post_event(tl, 0u, 800, 600, &empty);
    wl_resource_post_event(r, 0u, 1u);
}
static void srv_xs_ack(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static void (*srv_xs_impl[])(void) = {
    (void (*)(void))srv_xs_destroy, (void (*)(void))srv_xs_get_tl, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_xs_ack,
};
static void srv_wm_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_wm_get_xs(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surf) {
    (void)r; (void)surf;
    struct wl_resource *xs = wl_resource_create(c, &xdg_surface_iface, 1, id);
    wl_resource_set_implementation(xs, srv_xs_impl, NULL, NULL);
}
static void srv_wm_pong(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static void (*srv_wm_impl[])(void) = {
    (void (*)(void))srv_wm_destroy, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_wm_get_xs, (void (*)(void))srv_wm_pong,
};
static void bind_wm_base(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data; (void)v;
    struct wl_resource *r = wl_resource_create(c, &xdg_wm_base_iface, 1, id);
    wl_resource_set_implementation(r, srv_wm_impl, NULL, NULL);
}

// wl_seat / wl_keyboard
static void srv_kbd_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void (*srv_kbd_impl[])(void) = { (void (*)(void))srv_kbd_release };
static void srv_kbd_on_destroy(struct wl_resource *r) {
    pthread_mutex_lock(&g_srv.mu);
    if (g_srv.kbd_res == r) g_srv.kbd_res = NULL;
    pthread_mutex_unlock(&g_srv.mu);
}
static void srv_seat_get_ptr(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *p = wl_resource_create(c, &wl_pointer_interface, 5, id);
    wl_resource_set_implementation(p, srv_surf_impl, NULL, NULL);
}
static void srv_seat_get_kbd(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *k = wl_resource_create(c, &wl_keyboard_interface, 5, id);
    wl_resource_set_implementation(k, srv_kbd_impl, NULL, srv_kbd_on_destroy);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.kbd_res = k;
    pthread_mutex_unlock(&g_srv.mu);
}
static void srv_seat_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void (*srv_seat_impl[])(void) = {
    (void (*)(void))srv_seat_get_ptr, (void (*)(void))srv_seat_get_kbd,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_seat_release,
};
static void srv_seat_on_destroy(struct wl_resource *r) {
    pthread_mutex_lock(&g_srv.mu);
    if (g_srv.seat_res == r) g_srv.seat_res = NULL;
    pthread_mutex_unlock(&g_srv.mu);
}
static void bind_seat(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data;
    struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, (int)(v < 5u ? v : 5u), id);
    wl_resource_set_implementation(r, srv_seat_impl, NULL, srv_seat_on_destroy);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.seat_res = r;
    pthread_mutex_unlock(&g_srv.mu);
    wl_resource_post_event(r, 0u, 3u); // pointer + keyboard
}

// wl_data_offer / wl_data_source / wl_data_device / wl_data_device_manager
typedef struct {
    int is_dnd;
} SrvOfferData;

static void srv_offer_accept(struct wl_client *c, struct wl_resource *r, uint32_t s, const char *m) {
    (void)c; (void)r; (void)s; (void)m;
}
static void srv_offer_receive(struct wl_client *c, struct wl_resource *r, const char *mime, int32_t fd) {
    (void)c; (void)r;
    WriterArg *wa = (WriterArg *)calloc(1, sizeof(WriterArg));
    pthread_mutex_lock(&g_srv.mu);
    snprintf(g_srv.last_receive_mime, sizeof(g_srv.last_receive_mime), "%s", mime ? mime : "");
    wa->fd = fd;
    wa->data = g_srv.ext_payload;
    wa->len = g_srv.ext_payload_len;
    wa->delay_ms = g_srv.ext_delay_ms;
    wa->over_limit = g_srv.ext_stream_over_limit;
    wa->over_bytes = g_srv.ext_over_limit_bytes;
    pthread_mutex_unlock(&g_srv.mu);

    pthread_t wt;
    if (pthread_create(&wt, NULL, ext_writer_thread, wa) == 0) {
        pthread_detach(wt);
    } else {
        close(fd);
        free(wa);
    }
}
static void srv_offer_destroy_req(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    SrvOfferData *od = (SrvOfferData *)wl_resource_get_user_data(r);
    pthread_mutex_lock(&g_srv.mu);
    if (od && od->is_dnd) g_srv.dnd_offers_destroyed++;
    else g_srv.sel_offers_destroyed++;
    pthread_mutex_unlock(&g_srv.mu);
    wl_resource_destroy(r);
}
static void srv_offer_on_destroy(struct wl_resource *r) {
    free(wl_resource_get_user_data(r));
}
static void (*srv_offer_impl[])(void) = {
    (void (*)(void))srv_offer_accept,
    (void (*)(void))srv_offer_receive,
    (void (*)(void))srv_offer_destroy_req,
    (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop,
};

static void srv_src_offer(struct wl_client *c, struct wl_resource *r, const char *m) { (void)c; (void)r; (void)m; }
static void srv_src_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_src_on_destroy(struct wl_resource *r) {
    pthread_mutex_lock(&g_srv.mu);
    if (g_srv.client_data_src == r) g_srv.client_data_src = NULL;
    pthread_mutex_unlock(&g_srv.mu);
}
static void (*srv_src_impl[])(void) = {
    (void (*)(void))srv_src_offer, (void (*)(void))srv_src_destroy, (void (*)(void))srv_surf_noop,
};

static void srv_dd_start_drag(struct wl_client *c, struct wl_resource *r, void *a, void *b, void *d, uint32_t s) {
    (void)c; (void)r; (void)a; (void)b; (void)d; (void)s;
}
static void srv_dd_set_sel(struct wl_client *c, struct wl_resource *r, struct wl_resource *src, uint32_t serial) {
    (void)c; (void)r; (void)serial;
    pthread_mutex_lock(&g_srv.mu);
    g_srv.client_data_src = src;
    pthread_mutex_unlock(&g_srv.mu);
}
static void srv_dd_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_dd_on_destroy(struct wl_resource *r) {
    pthread_mutex_lock(&g_srv.mu);
    if (g_srv.data_dev_res == r) g_srv.data_dev_res = NULL;
    pthread_mutex_unlock(&g_srv.mu);
}
static void (*srv_dd_impl[])(void) = {
    (void (*)(void))srv_dd_start_drag, (void (*)(void))srv_dd_set_sel, (void (*)(void))srv_dd_release,
};

static void srv_ddm_create_src(struct wl_client *c, struct wl_resource *r, uint32_t id) {
    (void)r;
    struct wl_resource *s = wl_resource_create(c, &wl_data_source_interface, 3, id);
    wl_resource_set_implementation(s, srv_src_impl, NULL, srv_src_on_destroy);
}
static void srv_ddm_get_dd(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat) {
    (void)r; (void)seat;
    struct wl_resource *dd = wl_resource_create(c, &wl_data_device_interface, 3, id);
    wl_resource_set_implementation(dd, srv_dd_impl, NULL, srv_dd_on_destroy);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.data_dev_res = dd;
    pthread_mutex_unlock(&g_srv.mu);
}
static void (*srv_ddm_impl[])(void) = {
    (void (*)(void))srv_ddm_create_src, (void (*)(void))srv_ddm_get_dd,
};
static void bind_ddm(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data; (void)v;
    struct wl_resource *r = wl_resource_create(c, &wl_data_device_manager_interface, 3, id);
    wl_resource_set_implementation(r, srv_ddm_impl, NULL, NULL);
}

// zwp_text_input_manager_v3 / zwp_text_input_v3
static void srv_ti_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_ti_on_destroy(struct wl_resource *r) {
    pthread_mutex_lock(&g_srv.mu);
    if (g_srv.ti_res == r) g_srv.ti_res = NULL;
    pthread_mutex_unlock(&g_srv.mu);
}
static void (*srv_ti_impl[])(void) = {
    (void (*)(void))srv_ti_destroy, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
    (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
};
static void srv_tim_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static void srv_tim_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat) {
    (void)r; (void)seat;
    struct wl_resource *ti = wl_resource_create(c, &zwp_text_input_v3_iface, 1, id);
    wl_resource_set_implementation(ti, srv_ti_impl, NULL, srv_ti_on_destroy);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.ti_res = ti;
    pthread_mutex_unlock(&g_srv.mu);
}
static void (*srv_tim_impl[])(void) = { (void (*)(void))srv_tim_destroy, (void (*)(void))srv_tim_get };
static void bind_tim(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data; (void)v;
    struct wl_resource *r = wl_resource_create(c, &zwp_text_input_manager_v3_iface, 1, id);
    wl_resource_set_implementation(r, srv_tim_impl, NULL, NULL);
}

// xdg_activation_v1
static void srv_act_destroy(struct wl_client *c, struct wl_resource *r) {
    (void)c;
    pthread_mutex_lock(&g_srv.mu);
    g_srv.activation_destroyed++;
    pthread_mutex_unlock(&g_srv.mu);
    wl_resource_destroy(r);
}
static void (*srv_act_impl[])(void) = {
    (void (*)(void))srv_act_destroy, (void (*)(void))srv_surf_noop, (void (*)(void))srv_surf_noop,
};
static void bind_activation(struct wl_client *c, void *data, uint32_t v, uint32_t id) {
    (void)data; (void)v;
    struct wl_resource *r = wl_resource_create(c, &xdg_activation_v1_iface, 1, id);
    wl_resource_set_implementation(r, srv_act_impl, NULL, NULL);
    pthread_mutex_lock(&g_srv.mu);
    g_srv.activation_bound++;
    pthread_mutex_unlock(&g_srv.mu);
}

static void *server_loop(void *arg) {
    (void)arg;
    struct wl_event_loop *el = wl_display_get_event_loop(g_srv.display);
    int el_fd = wl_event_loop_get_fd(el);
    for (;;) {
        wl_display_flush_clients(g_srv.display);
        struct pollfd fds[2] = {
            { .fd = el_fd, .events = POLLIN, .revents = 0 },
            { .fd = g_srv.stop_pipe[0], .events = POLLIN, .revents = 0 },
        };
        int rc = poll(fds, 2, 50);
        int quit = 0;
        if (rc > 0 && (fds[1].revents & POLLIN)) {
            uint8_t b[32];
            ssize_t r = read(g_srv.stop_pipe[0], b, sizeof(b));
            for (ssize_t i = 0; i < r; i++) {
                if (b[i] == 1) quit = 1;
            }
        }
        wl_event_loop_dispatch(el, 0);
        pthread_mutex_lock(&g_srv.mu);
        if (g_srv.job_fn) {
            SrvJobFn fn = g_srv.job_fn;
            void *jarg = g_srv.job_arg;
            g_srv.job_fn = NULL;
            g_srv.job_arg = NULL;
            pthread_mutex_unlock(&g_srv.mu);
            fn(jarg);
            wl_display_flush_clients(g_srv.display);
            pthread_mutex_lock(&g_srv.mu);
            g_srv.job_done = 1;
            pthread_cond_signal(&g_srv.cv);
        }
        pthread_mutex_unlock(&g_srv.mu);
        if (quit) break;
    }
    return NULL;
}

static void srv_wake(void) {
    uint8_t b = 2;
    ssize_t _w = write(g_srv.stop_pipe[1], &b, 1);
    (void)_w;
}

static void srv_exec(SrvJobFn fn, void *arg) {
    pthread_mutex_lock(&g_srv.mu);
    g_srv.job_fn = fn;
    g_srv.job_arg = arg;
    g_srv.job_done = 0;
    srv_wake();
    while (!g_srv.job_done) {
        pthread_cond_wait(&g_srv.cv, &g_srv.mu);
    }
    pthread_mutex_unlock(&g_srv.mu);
}

static void server_start(void) {
    memset(&g_srv, 0, sizeof(g_srv));
    pthread_mutex_init(&g_srv.mu, NULL);
    pthread_cond_init(&g_srv.cv, NULL);
    CHECK(pipe2(g_srv.stop_pipe, O_CLOEXEC | O_NONBLOCK) == 0);

    bind_wayland_types();
    g_srv.display = wl_display_create();
    CHECK(g_srv.display != NULL);

    snprintf(g_srv.sock_name, sizeof(g_srv.sock_name), "hirsel-win-test-%d", (int)getpid());
    char runtime_dir[128];
    snprintf(runtime_dir, sizeof(runtime_dir), "/tmp/hirsel-win-test-%d", (int)getpid());
    mkdir(runtime_dir, 0700);
    setenv("XDG_RUNTIME_DIR", runtime_dir, 1);
    CHECK(wl_display_add_socket(g_srv.display, g_srv.sock_name) == 0);
    setenv("WAYLAND_DISPLAY", g_srv.sock_name, 1);

    wl_global_create(g_srv.display, &wl_compositor_interface, 4, NULL, bind_compositor);
    wl_global_create(g_srv.display, &xdg_wm_base_iface, 1, NULL, bind_wm_base);
    wl_global_create(g_srv.display, &wl_seat_interface, 5, NULL, bind_seat);
    wl_global_create(g_srv.display, &wl_data_device_manager_interface, 3, NULL, bind_ddm);
    wl_global_create(g_srv.display, &zwp_text_input_manager_v3_iface, 1, NULL, bind_tim);
    wl_global_create(g_srv.display, &xdg_activation_v1_iface, 1, NULL, bind_activation);

    CHECK(pthread_create(&g_srv.thread, NULL, server_loop, NULL) == 0);
}

static void server_stop(void) {
    uint8_t b = 1;
    ssize_t _w = write(g_srv.stop_pipe[1], &b, 1);
    (void)_w;
    pthread_join(g_srv.thread, NULL);
    wl_display_destroy(g_srv.display);
    close(g_srv.stop_pipe[0]);
    close(g_srv.stop_pipe[1]);
    char runtime_dir[128];
    snprintf(runtime_dir, sizeof(runtime_dir), "/tmp/hirsel-win-test-%d", (int)getpid());
    rmdir(runtime_dir);
    pthread_cond_destroy(&g_srv.cv);
    pthread_mutex_destroy(&g_srv.mu);
}

// Helper: drain initial window events.
static void drain_events(void *w) {
    uint32_t ring[64 * EV_WORDS];
    while (hlinw_poll_events(w, 0, ring, 64 * EV_WORDS) > 0) {}
}

// Helper: install an external clipboard selection from the server side.
typedef struct {
    const char *const *mimes;
    size_t n_mimes;
    const uint8_t *payload;
    size_t len;
    int delay_ms;
    int over_limit;
    uint64_t over_bytes;
} ExtSelArg;

static void job_set_external_selection(void *p) {
    ExtSelArg *a = (ExtSelArg *)p;
    if (g_srv.client_data_src) {
        // wl_data_source.cancelled (opcode 2)
        wl_resource_post_event(g_srv.client_data_src, 2u);
        g_srv.client_data_src = NULL;
    }
    g_srv.ext_payload = a->payload;
    g_srv.ext_payload_len = a->len;
    g_srv.ext_delay_ms = a->delay_ms;
    g_srv.ext_stream_over_limit = a->over_limit;
    g_srv.ext_over_limit_bytes = a->over_bytes;
    g_srv.last_receive_mime[0] = '\0';

    struct wl_resource *dd = g_srv.data_dev_res;
    if (dd) {
        struct wl_client *cl = wl_resource_get_client(dd);
        struct wl_resource *offer = wl_resource_create(cl, &wl_data_offer_interface, 3, 0);
        SrvOfferData *od = (SrvOfferData *)calloc(1, sizeof(SrvOfferData));
        od->is_dnd = 0;
        wl_resource_set_implementation(offer, srv_offer_impl, od, srv_offer_on_destroy);
        // wl_data_device.data_offer (opcode 0)
        wl_resource_post_event(dd, 0u, offer);
        for (size_t i = 0; i < a->n_mimes; i++) {
            // wl_data_offer.offer (opcode 0)
            wl_resource_post_event(offer, 0u, a->mimes[i]);
        }
        // wl_data_device.selection (opcode 5)
        wl_resource_post_event(dd, 5u, offer);
    }
}

static void srv_set_external_selection(const char *const *mimes, size_t n_mimes,
                                       const uint8_t *payload, size_t len, int delay_ms,
                                       int over_limit, uint64_t over_bytes) {
    if (g_wl.display) wl_display_roundtrip(g_wl.display);
    ExtSelArg a = { mimes, n_mimes, payload, len, delay_ms, over_limit, over_bytes };
    srv_exec(job_set_external_selection, &a);
}

// Helper: poll until EV_CLIPBOARD_PASTE arrives (bounded).
static int wait_paste(void *w, uint32_t *out_status, uint32_t *out_a1, uint8_t **out_data, uint32_t *out_len) {
    uint32_t ring[64 * EV_WORDS];
    uint64_t deadline = mono_ms() + 5000u;
    while (mono_ms() < deadline) {
        uint32_t n = hlinw_poll_events(w, 20, ring, 64 * EV_WORDS);
        for (uint32_t i = 0; i < n; i++) {
            if (ring[i * EV_WORDS] == EV_CLIPBOARD_PASTE) {
                *out_status = ring[i * EV_WORDS + 1];
                if (out_a1) *out_a1 = ring[i * EV_WORDS + 2];
                uint32_t sz = hlinw_event_payload(w, i, NULL, 0);
                if (out_len) *out_len = sz;
                if (out_data) {
                    *out_data = sz ? (uint8_t *)malloc(sz + 1u) : NULL;
                    if (*out_data) {
                        uint32_t got = hlinw_event_payload(w, i, *out_data, sz);
                        CHECK(got == sz);
                        (*out_data)[sz] = 0;
                    }
                }
                return 1;
            }
        }
    }
    return 0;
}

// ---- Test 1 & 2: Shared connection, multi-window copy/paste, async slow paste, MIME, >4096B, >64MiB ----
static void test_clipboard_and_shared_conn(void) {
    uint64_t ma[5] = {0}, mb[5] = {0};
    void *wa = hlinw_open((const uint8_t *)"A", 1, 400, 300, ma, 5);
    void *wb = hlinw_open((const uint8_t *)"B", 1, 400, 300, mb, 5);
    CHECK(wa != NULL && wb != NULL);
    // One shared Wayland display connection across both windows.
    CHECK(ma[0] != 0 && ma[0] == mb[0]);
    CHECK(ma[1] != 0 && mb[1] != 0 && ma[1] != mb[1]);
    drain_events(wa);
    drain_events(wb);

    // Same-process copy on A, paste on B: no deadlock, fast.
    const char *msg_a = "from-window-A";
    CHECK(hlinw_clipboard_set(wa, (const uint8_t *)msg_a, strlen(msg_a)) == 0);
    uint64_t t0 = mono_ms();
    CHECK(hlinw_clipboard_request(wb) == 0);
    uint32_t st = 99, len = 0;
    uint8_t *got = NULL;
    CHECK(wait_paste(wb, &st, NULL, &got, &len));
    CHECK(mono_ms() - t0 < 100u);
    CHECK(st == CLIP_PASTE_OK && len == strlen(msg_a) && got && strcmp((char *)got, msg_a) == 0);
    free(got);

    // Slow external owner (80ms delay): clipboard_request and poll(0) must NOT block.
    const char *slow_msg = "slow-owner-ok";
    const char *m_utf8[] = { "text/plain;charset=utf-8" };
    srv_set_external_selection(m_utf8, 1, (const uint8_t *)slow_msg, strlen(slow_msg), 80, 0, 0);
    uint32_t ring[64 * EV_WORDS];
    hlinw_poll_events(wb, 30, ring, 64 * EV_WORDS);

    uint64_t r0 = mono_ms();
    CHECK(hlinw_clipboard_request(wb) == 0);
    uint64_t r1 = mono_ms();
    CHECK(r1 - r0 < 30u);
    uint32_t n0 = hlinw_poll_events(wb, 0, ring, 64 * EV_WORDS);
    uint64_t r2 = mono_ms();
    CHECK(r2 - r1 < 30u);
    (void)n0;
    got = NULL;
    CHECK(wait_paste(wb, &st, NULL, &got, &len));
    CHECK(st == CLIP_PASTE_OK && len == strlen(slow_msg) && got && strcmp((char *)got, slow_msg) == 0);
    free(got);

    // External owner offering ONLY UTF8_STRING.
    const char *u8s_msg = "utf8-string-only";
    const char *m_u8s[] = { "UTF8_STRING" };
    srv_set_external_selection(m_u8s, 1, (const uint8_t *)u8s_msg, strlen(u8s_msg), 0, 0, 0);
    hlinw_poll_events(wb, 30, ring, 64 * EV_WORDS);
    CHECK(hlinw_clipboard_request(wb) == 0);
    got = NULL;
    CHECK(wait_paste(wb, &st, NULL, &got, &len));
    CHECK(st == CLIP_PASTE_OK && len == strlen(u8s_msg) && got && strcmp((char *)got, u8s_msg) == 0);
    pthread_mutex_lock(&g_srv.mu);
    CHECK(strcmp(g_srv.last_receive_mime, "UTF8_STRING") == 0);
    pthread_mutex_unlock(&g_srv.mu);
    free(got);

    // Large UTF-8 payload (> 4096 bytes) with 3-byte char straddling byte 4095..4097.
    size_t big_len = 100000u;
    uint8_t *big = (uint8_t *)malloc(big_len);
    memset(big, 'x', big_len);
    big[4095] = 0xE3; big[4096] = 0x81; big[4097] = 0x82; // 'あ'
    srv_set_external_selection(m_utf8, 1, big, big_len, 0, 0, 0);
    hlinw_poll_events(wb, 30, ring, 64 * EV_WORDS);
    CHECK(hlinw_clipboard_request(wb) == 0);
    got = NULL;
    CHECK(wait_paste(wb, &st, NULL, &got, &len));
    CHECK(st == CLIP_PASTE_OK && len == big_len && got && memcmp(got, big, big_len) == 0);
    free(got);
    free(big);

    // External sender exceeding CLIPBOARD_LIMIT (64 MiB + 1B) -> visible refusal.
    srv_set_external_selection(m_utf8, 1, NULL, 0, 0, 1, (uint64_t)CLIPBOARD_LIMIT + 4096u);
    hlinw_poll_events(wb, 30, ring, 64 * EV_WORDS);
    CHECK(hlinw_clipboard_request(wb) == 0);
    uint32_t lim_out = 0;
    got = NULL;
    CHECK(wait_paste(wb, &st, &lim_out, &got, &len));
    CHECK(st == CLIP_PASTE_TOO_LARGE && lim_out == CLIPBOARD_LIMIT && len == 0 && got == NULL);

    hlinw_close(wb);
    hlinw_close(wa);
}

// ---- Test 3: Outgoing clipboard (over-limit refusal, MIME check, >64KiB async send, SIGPIPE) ----
typedef struct {
    const char *mime;
    int fd;
} SendSrcArg;

static void job_data_src_send(void *p) {
    SendSrcArg *a = (SendSrcArg *)p;
    CHECK(g_srv.client_data_src != NULL);
    if (g_srv.client_data_src) {
        wl_resource_post_event(g_srv.client_data_src, 1u, a->mime, a->fd);
    }
}

static void test_clipboard_send(void) {
    uint64_t m[5] = {0};
    void *w = hlinw_open((const uint8_t *)"S", 1, 400, 300, m, 5);
    CHECK(w != NULL);
    drain_events(w);

    // Refusal above CLIPBOARD_LIMIT without modifying existing clipboard.
    CHECK(hlinw_clipboard_set(w, (const uint8_t *)"keep", 4) == 0);
    CHECK(hlinw_clipboard_set(w, (const uint8_t *)"x", (uint64_t)CLIPBOARD_LIMIT + 1u) == -3);
    CHECK(hlinw_clipboard_request(w) == 0);
    uint32_t st = 99, len = 0;
    uint8_t *got = NULL;
    CHECK(wait_paste(w, &st, NULL, &got, &len));
    CHECK(st == CLIP_PASTE_OK && len == 4 && got && memcmp(got, "keep", 4) == 0);
    free(got);

    // 256 KiB outgoing copy (> 64 KiB pipe buffer).
    size_t send_len = 256u * 1024u;
    uint8_t *payload = (uint8_t *)malloc(send_len);
    for (size_t i = 0; i < send_len; i++) payload[i] = (uint8_t)('a' + (i % 26));
    CHECK(hlinw_clipboard_set(w, payload, send_len) == 0);
    wl_display_roundtrip(g_wl.display);

    // Unsupported MIME: server sends image/png -> client closes fd with 0 bytes.
    uint32_t ring[64 * EV_WORDS];
    int bad_pipe[2];
    CHECK(pipe2(bad_pipe, O_CLOEXEC) == 0);
    SendSrcArg bad_arg = { "image/png", bad_pipe[1] };
    srv_exec(job_data_src_send, &bad_arg);
    close(bad_pipe[1]);
    wl_display_roundtrip(g_wl.display);
    hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    uint8_t tmp[16];
    CHECK(read(bad_pipe[0], tmp, sizeof(tmp)) == 0);
    close(bad_pipe[0]);

    // Large async non-blocking send of 256 KiB over real pipe.
    int big_pipe[2];
    CHECK(pipe2(big_pipe, O_CLOEXEC | O_NONBLOCK) == 0);
    SendSrcArg big_arg = { "UTF8_STRING", big_pipe[1] };
    srv_exec(job_data_src_send, &big_arg);
    close(big_pipe[1]);

    uint8_t *recv_buf = (uint8_t *)malloc(send_len);
    size_t recv_off = 0;
    uint64_t deadline = mono_ms() + 3000u;
    while (recv_off < send_len && mono_ms() < deadline) {
        hlinw_poll_events(w, 5, ring, 64 * EV_WORDS);
        for (;;) {
            ssize_t r = read(big_pipe[0], recv_buf + recv_off, send_len - recv_off);
            if (r > 0) recv_off += (size_t)r;
            else break;
        }
    }
    close(big_pipe[0]);
    CHECK(recv_off == send_len && memcmp(recv_buf, payload, send_len) == 0);
    free(recv_buf);
    free(payload);

    // SIGPIPE test in a forked child with default SIGPIPE disposition (SIG_DFL).
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGPIPE, SIG_DFL);
        int bp[2];
        if (pipe2(bp, O_CLOEXEC) != 0) _exit(10);
        close(bp[0]); // broken pipe
        on_data_src_send(&g_wl, g_wl.data_src, "text/plain;charset=utf-8", bp[1]);
        _exit(0);
    }
    int wstatus = 0;
    CHECK(waitpid(pid, &wstatus, 0) == pid);
    CHECK(WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);

    hlinw_close(w);
}

// ---- Test 4: DnD offer destruction & selection non-clobber ----
static void job_dnd_cycles(void *p) {
    (void)p;
    g_srv.dnd_offers_destroyed = 0;
    for (int i = 0; i < 3; i++) {
        struct wl_client *cl = wl_resource_get_client(g_srv.data_dev_res);
        struct wl_resource *offer = wl_resource_create(cl, &wl_data_offer_interface, 3, 0);
        SrvOfferData *od = (SrvOfferData *)calloc(1, sizeof(SrvOfferData));
        od->is_dnd = 1;
        wl_resource_set_implementation(offer, srv_offer_impl, od, srv_offer_on_destroy);
        wl_resource_post_event(g_srv.data_dev_res, 0u, offer); // data_offer
        wl_resource_post_event(offer, 0u, "text/uri-list");     // non-UTF8 mime
        wl_resource_post_event(g_srv.data_dev_res, 1u, (uint32_t)(10 + i), g_srv.last_surface, 0, 0, offer); // enter
        wl_resource_post_event(g_srv.data_dev_res, 2u);        // leave
    }
}

static void test_dnd_offers(void) {
    uint64_t m[5] = {0};
    void *w = hlinw_open((const uint8_t *)"D", 1, 400, 300, m, 5);
    CHECK(w != NULL);
    drain_events(w);

    const char *kept = "kept-selection";
    const char *m_utf8[] = { "text/plain;charset=utf-8" };
    srv_set_external_selection(m_utf8, 1, (const uint8_t *)kept, strlen(kept), 0, 0, 0);
    wl_display_roundtrip(g_wl.display);

    srv_exec(job_dnd_cycles, NULL);
    // Two roundtrips: first receives enter/leave and sends wl_data_offer.destroy; second confirms server processed destroy.
    wl_display_roundtrip(g_wl.display);
    wl_display_roundtrip(g_wl.display);
    pthread_mutex_lock(&g_srv.mu);
    CHECK(g_srv.dnd_offers_destroyed == 3);
    pthread_mutex_unlock(&g_srv.mu);

    // Selection must still work after DnD cycles.
    CHECK(hlinw_clipboard_request(w) == 0);
    uint32_t st = 99, len = 0;
    uint8_t *got = NULL;
    CHECK(wait_paste(w, &st, NULL, &got, &len));
    CHECK(st == CLIP_PASTE_OK && len == strlen(kept) && got && strcmp((char *)got, kept) == 0);
    free(got);

    hlinw_close(w);
}

// ---- Test 5: zwp_text_input_v3 done ordering, per-event payloads, omitted preedit clear ----
static void job_ime_step1(void *p) {
    (void)p;
    struct wl_resource *ti = g_srv.ti_res;
    CHECK(ti != NULL);
    if (!ti) return;
    wl_resource_post_event(ti, 0u, g_srv.last_surface); // enter
    wl_resource_post_event(ti, 3u, "first");
    wl_resource_post_event(ti, 5u, 1u);
    wl_resource_post_event(ti, 2u, "second", 1, 4);
    wl_resource_post_event(ti, 5u, 2u);
}

static void job_ime_step2(void *p) {
    (void)p;
    struct wl_resource *ti = g_srv.ti_res;
    wl_resource_post_event(ti, 4u, 2u, 1u);      // delete_surrounding_text
    wl_resource_post_event(ti, 3u, "ab");        // commit_string
    wl_resource_post_event(ti, 2u, "cd", 0, 2);  // preedit_string
    wl_resource_post_event(ti, 5u, 3u);          // done #3
    wl_resource_post_event(ti, 5u, 4u);          // bare done #4 (clears "cd", no replay!)
    wl_resource_post_event(ti, 5u, 5u);          // bare done #5 (emits nothing)
}

static void job_ime_step3(void *p) {
    (void)p;
    struct wl_resource *ti = g_srv.ti_res;
    wl_resource_post_event(ti, 2u, "held", 0, 4);
    wl_resource_post_event(ti, 5u, 6u);
    wl_resource_post_event(ti, 1u, g_srv.last_surface); // leave
}

static void test_ime_done_protocol(void) {
    uint64_t m[5] = {0};
    void *w = hlinw_open((const uint8_t *)"I", 1, 400, 300, m, 5);
    CHECK(w != NULL);
    drain_events(w);

    srv_exec(job_ime_step1, NULL);
    wl_display_roundtrip(g_wl.display);

    uint32_t ring[64 * EV_WORDS];
    uint32_t n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    CHECK(n == 2u);
    if (n == 2u) {
        char b0[32] = {0}, b1[32] = {0};
        CHECK(ring[0] == EV_IME_COMMIT);
        CHECK(hlinw_event_payload(w, 0, (uint8_t *)b0, sizeof(b0)) == 5u && strcmp(b0, "first") == 0);
        CHECK(ring[EV_WORDS] == EV_IME_PREEDIT && ring[EV_WORDS + 2] == 1u && ring[EV_WORDS + 3] == 4u);
        CHECK(hlinw_event_payload(w, 1, (uint8_t *)b1, sizeof(b1)) == 6u && strcmp(b1, "second") == 0);
    }

    // (b) Single done with delete_surrounding(2, 1) + commit("ab") + preedit("cd", 0, 2)
    //     while preedit "second" is active, followed by (c) bare done and (d) another bare done.
    srv_exec(job_ime_step2, NULL);
    wl_display_roundtrip(g_wl.display);

    n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    CHECK(n == 5u);
    if (n == 5u) {
        char buf[32];
        // 0: clear active preedit before surrounding delete
        CHECK(ring[0 * EV_WORDS] == EV_IME_PREEDIT && hlinw_event_payload(w, 0, NULL, 0) == 0u);
        // 1: delete surrounding (2, 1)
        CHECK(ring[1 * EV_WORDS] == EV_IME_DELETE && ring[1 * EV_WORDS + 1] == 2u && ring[1 * EV_WORDS + 2] == 1u);
        // 2: commit "ab"
        memset(buf, 0, sizeof(buf));
        CHECK(ring[2 * EV_WORDS] == EV_IME_COMMIT);
        CHECK(hlinw_event_payload(w, 2, (uint8_t *)buf, sizeof(buf)) == 2u && strcmp(buf, "ab") == 0);
        // 3: preedit "cd"
        memset(buf, 0, sizeof(buf));
        CHECK(ring[3 * EV_WORDS] == EV_IME_PREEDIT && ring[3 * EV_WORDS + 2] == 0u && ring[3 * EV_WORDS + 3] == 2u);
        CHECK(hlinw_event_payload(w, 3, (uint8_t *)buf, sizeof(buf)) == 2u && strcmp(buf, "cd") == 0);
        // 4: bare done #4 clears preedit "cd" with empty preedit
        CHECK(ring[4 * EV_WORDS] == EV_IME_PREEDIT && hlinw_event_payload(w, 4, NULL, 0) == 0u);
    }

    // (e) Active preedit cleared on leave.
    srv_exec(job_ime_step3, NULL);
    wl_display_roundtrip(g_wl.display);

    n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    CHECK(n == 2u);
    if (n == 2u) {
        CHECK(ring[0 * EV_WORDS] == EV_IME_PREEDIT && hlinw_event_payload(w, 0, NULL, 0) == 4u);
        CHECK(ring[1 * EV_WORDS] == EV_IME_PREEDIT && hlinw_event_payload(w, 1, NULL, 0) == 0u);
    }

    hlinw_close(w);
}

// ---- Test 6: XKB Compose locale, leave/keymap reset, repeat during compose ----
static const char k_test_keymap[] =
    "xkb_keymap {\n"
    "xkb_keycodes \"evdev\" { minimum = 8; maximum = 255;\n"
    "  <AC01> = 38; <AB03> = 54; <AE12> = 21; <AD11> = 34; <COMP> = 135;\n"
    "};\n"
    "xkb_types \"complete\" {\n"
    "  type \"ONE_LEVEL\" { modifiers = none; };\n"
    "};\n"
    "xkb_compatibility \"complete\" {};\n"
    "xkb_symbols \"pc\" {\n"
    "  key <AC01> { [ a ] };\n"
    "  key <AB03> { [ c ] };\n"
    "  key <AE12> { [ equal ] };\n"
    "  key <AD11> { [ dead_acute ] };\n"
    "  key <COMP> { [ Multi_key ] };\n"
    "};\n"
    "};\n";

typedef struct {
    int fd;
    uint32_t len;
} KeymapArg;

static void job_send_keymap(void *p) {
    KeymapArg *a = (KeymapArg *)p;
    wl_resource_post_event(g_srv.kbd_res, 0u, 1u, a->fd, a->len);
}

static void srv_send_keymap(void) {
    int fd = memfd_create("xkb", MFD_CLOEXEC);
    CHECK(fd >= 0);
    size_t len = sizeof(k_test_keymap); // includes NUL
    CHECK(write(fd, k_test_keymap, len) == (ssize_t)len);
    lseek(fd, 0, SEEK_SET);
    KeymapArg a = { fd, (uint32_t)len };
    srv_exec(job_send_keymap, &a);
    close(fd);
}

static void job_kbd_step1(void *p) {
    (void)p;
    struct wl_array empty = { 0, 0, NULL };
    wl_resource_post_event(g_srv.kbd_res, 5u, 200, 10); // repeat_info: 200/s, 10ms delay
    wl_resource_post_event(g_srv.kbd_res, 1u, 1u, g_srv.last_surface, &empty); // enter
    // (a) pt_BR.UTF-8: <dead_acute> (evdev 26 -> xkb 34) + <c> (evdev 46 -> xkb 54) => U+00E7 ('ç')
    wl_resource_post_event(g_srv.kbd_res, 3u, 2u, 10u, 26u, 1u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 3u, 11u, 26u, 0u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 4u, 12u, 46u, 1u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 5u, 13u, 46u, 0u);
}

static void job_kbd_step2(void *p) {
    (void)p;
    struct wl_array empty = { 0, 0, NULL };
    wl_resource_post_event(g_srv.kbd_res, 3u, 6u, 20u, 26u, 1u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 7u, 21u, 26u, 0u);
    wl_resource_post_event(g_srv.kbd_res, 2u, 8u, g_srv.last_surface);         // leave
    wl_resource_post_event(g_srv.kbd_res, 1u, 9u, g_srv.last_surface, &empty); // enter
    wl_resource_post_event(g_srv.kbd_res, 3u, 10u, 22u, 30u, 1u);              // 'a'
    wl_resource_post_event(g_srv.kbd_res, 3u, 11u, 23u, 30u, 0u);
}

static void job_kbd_step3a(void *p) {
    (void)p;
    wl_resource_post_event(g_srv.kbd_res, 3u, 12u, 30u, 26u, 1u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 13u, 31u, 26u, 0u);
}

static void job_kbd_step3b(void *p) {
    (void)p;
    wl_resource_post_event(g_srv.kbd_res, 3u, 14u, 32u, 30u, 1u);
    wl_resource_post_event(g_srv.kbd_res, 3u, 15u, 33u, 30u, 0u);
}

static void job_kbd_step4(void *p) {
    (void)p;
    wl_resource_post_event(g_srv.kbd_res, 3u, 16u, 40u, 127u, 1u); // Multi_key down
    wl_resource_post_event(g_srv.kbd_res, 3u, 17u, 41u, 127u, 0u); // Multi_key up
    wl_resource_post_event(g_srv.kbd_res, 3u, 18u, 42u, 13u, 1u);  // '=' down (held!)
}

static void test_xkb_compose(void) {
    setenv("LC_ALL", "pt_BR.UTF-8", 1);
    uint64_t m[5] = {0};
    void *w = hlinw_open((const uint8_t *)"K", 1, 400, 300, m, 5);
    CHECK(w != NULL);
    drain_events(w);

    srv_send_keymap();
    srv_exec(job_kbd_step1, NULL);
    wl_display_roundtrip(g_wl.display);

    uint32_t ring[64 * EV_WORDS];
    uint32_t n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    uint32_t composed_cp = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ring[i * EV_WORDS] == EV_KEY_DOWN && ring[i * EV_WORDS + 1] != 0) {
            composed_cp = ring[i * EV_WORDS + 1];
        }
    }
    CHECK(composed_cp == 0x00E7u); // 'ç' in pt_BR.UTF-8, NOT 0x0107 ('ć')

    // (b) Reset compose on wl_keyboard.leave: <dead_acute>, leave, enter, <a> (evdev 30) => 'a' (0x61), NOT 'á' (0xE1)
    srv_exec(job_kbd_step2, NULL);
    wl_display_roundtrip(g_wl.display);

    n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    uint32_t cp_after_leave = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ring[i * EV_WORDS] == EV_KEY_DOWN && ring[i * EV_WORDS + 1] != 0) {
            cp_after_leave = ring[i * EV_WORDS + 1];
        }
    }
    CHECK(cp_after_leave == 'a');

    // (c) Reset compose on wl_keyboard.keymap: <dead_acute>, keymap, <a> => 'a'
    srv_exec(job_kbd_step3a, NULL);
    wl_display_roundtrip(g_wl.display);
    hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);

    srv_send_keymap();
    srv_exec(job_kbd_step3b, NULL);
    wl_display_roundtrip(g_wl.display);

    n = hlinw_poll_events(w, 0, ring, 64 * EV_WORDS);
    uint32_t cp_after_km = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ring[i * EV_WORDS] == EV_KEY_DOWN && ring[i * EV_WORDS + 1] != 0) {
            cp_after_km = ring[i * EV_WORDS + 1];
        }
    }
    CHECK(cp_after_km == 'a');

    // (d) Hold printable key '=' (evdev 13 -> xkb 21) after <Multi_key> (evdev 127 -> xkb 135):
    //     must stay in COMPOSING and emit ZERO raw '=' codepoints on key repeat!
    srv_exec(job_kbd_step4, NULL);
    wl_display_roundtrip(g_wl.display);

    int raw_eq_emitted = 0;
    uint64_t end_ms = mono_ms() + 45u;
    while (mono_ms() < end_ms) {
        n = hlinw_poll_events(w, 10, ring, 64 * EV_WORDS);
        for (uint32_t i = 0; i < n; i++) {
            if (ring[i * EV_WORDS] == EV_KEY_DOWN && ring[i * EV_WORDS + 1] == '=') {
                raw_eq_emitted++;
            }
        }
    }
    CHECK(raw_eq_emitted == 0);

    hlinw_close(w);
}

static void job_noop(void *p) { (void)p; }

// ---- Test 8: xdg_activation_v1 destroyed on close ----
static void test_activation_cleanup(void) {
    pthread_mutex_lock(&g_srv.mu);
    g_srv.activation_bound = 0;
    g_srv.activation_destroyed = 0;
    pthread_mutex_unlock(&g_srv.mu);

    for (int i = 0; i < 4; i++) {
        uint64_t m[5] = {0};
        void *w = hlinw_open((const uint8_t *)"Act", 3, 300, 200, m, 5);
        CHECK(w != NULL);
        hlinw_close(w);
        srv_exec(job_noop, NULL);
    }

    pthread_mutex_lock(&g_srv.mu);
    CHECK(g_srv.activation_bound == 4);
    CHECK(g_srv.activation_destroyed == 4);
    pthread_mutex_unlock(&g_srv.mu);
}

// ---- Test 9: Open failure diagnostics (missing env, dead socket, missing globals) ----
typedef struct {
    struct wl_display *d;
    int stop_fd;
} MiniSrv;

static void *mini_server_loop(void *arg) {
    MiniSrv *ms = (MiniSrv *)arg;
    struct wl_event_loop *el = wl_display_get_event_loop(ms->d);
    int el_fd = wl_event_loop_get_fd(el);
    for (;;) {
        wl_display_flush_clients(ms->d);
        struct pollfd fds[2] = {
            { .fd = el_fd, .events = POLLIN, .revents = 0 },
            { .fd = ms->stop_fd, .events = POLLIN, .revents = 0 },
        };
        if (poll(fds, 2, 50) > 0 && (fds[1].revents & POLLIN)) break;
        wl_event_loop_dispatch(el, 0);
    }
    return NULL;
}

static uint64_t try_open_against_partial_compositor(int with_compositor, int with_wm_base) {
    struct wl_display *d = wl_display_create();
    CHECK(d != NULL);
    int sp[2];
    CHECK(pipe2(sp, O_CLOEXEC | O_NONBLOCK) == 0);
    char sock[96];
    snprintf(sock, sizeof(sock), "hirsel-partial-%d-%d%d", (int)getpid(), with_compositor, with_wm_base);
    CHECK(wl_display_add_socket(d, sock) == 0);
    if (with_compositor) wl_global_create(d, &wl_compositor_interface, 4, NULL, bind_compositor);
    if (with_wm_base) wl_global_create(d, &xdg_wm_base_iface, 1, NULL, bind_wm_base);

    MiniSrv ms = { d, sp[0] };
    pthread_t th;
    CHECK(pthread_create(&th, NULL, mini_server_loop, &ms) == 0);
    setenv("WAYLAND_DISPLAY", sock, 1);

    uint64_t meta[5] = { 0 };
    void *w = hlinw_open((const uint8_t *)"P", 1, 300, 200, meta, 5);
    CHECK(w == NULL);

    uint8_t b = 1;
    ssize_t _w = write(sp[1], &b, 1);
    (void)_w;
    pthread_join(th, NULL);
    close(sp[0]);
    close(sp[1]);
    wl_display_destroy(d);
    return meta[0];
}

static void test_open_errors(void) {
    char saved_wd[128] = {0}, saved_xr[128] = {0};
    const char *wd = getenv("WAYLAND_DISPLAY");
    const char *xr = getenv("XDG_RUNTIME_DIR");
    if (wd) snprintf(saved_wd, sizeof(saved_wd), "%s", wd);
    if (xr) snprintf(saved_xr, sizeof(saved_xr), "%s", xr);

    uint64_t meta[5] = {0};
    unsetenv("WAYLAND_SOCKET");
    unsetenv("WAYLAND_DISPLAY");
    CHECK(hlinw_open((const uint8_t *)"E", 1, 300, 200, meta, 5) == NULL);
    CHECK(meta[0] == WIN_OPEN_ERR_NO_WAYLAND_DISPLAY);

    setenv("WAYLAND_DISPLAY", "hirsel-no-such-socket", 1);
    unsetenv("XDG_RUNTIME_DIR");
    meta[0] = 0;
    CHECK(hlinw_open((const uint8_t *)"E", 1, 300, 200, meta, 5) == NULL);
    CHECK(meta[0] == WIN_OPEN_ERR_NO_RUNTIME_DIR);

    setenv("XDG_RUNTIME_DIR", saved_xr, 1);
    meta[0] = 0;
    CHECK(hlinw_open((const uint8_t *)"E", 1, 300, 200, meta, 5) == NULL);
    CHECK(meta[0] == WIN_OPEN_ERR_CONNECT_FAILED);

    CHECK(try_open_against_partial_compositor(1, 0) == WIN_OPEN_ERR_MISSING_XDG_WM_BASE);
    CHECK(try_open_against_partial_compositor(0, 1) == WIN_OPEN_ERR_MISSING_COMPOSITOR);

    if (saved_xr[0]) setenv("XDG_RUNTIME_DIR", saved_xr, 1);
    if (saved_wd[0]) setenv("WAYLAND_DISPLAY", saved_wd, 1);
}

int main(void) {
    server_start();
    test_clipboard_and_shared_conn();
    test_clipboard_send();
    test_dnd_offers();
    test_ime_done_protocol();
    test_xkb_compose();
    test_activation_cleanup();
    test_open_errors();
    server_stop();
    printf(failures ? "%d failures\n" : "win_test: ok\n", failures);
    return failures ? 1 : 0;
}
