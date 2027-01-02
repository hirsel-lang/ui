// Single-TU Linux Wayland + XKB + eventfd window pump for Hirsel UI.
// Admitted by FFI-3:
// - Every internal symbol and xdg-shell/fractional-scale wl_interface is `static` (no unprefixed globals).
// - Only imports symbols from glibc.symbols, wayland-client.symbols, and xkbcommon.symbols.
// - No dlopen, no constructors, no executable stack.

#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include <time.h>

#include "hlinw_abi.h"

static ssize_t fd_read_bytes(int fd, void *buf, size_t len) {
    return (ssize_t)syscall(SYS_read, fd, buf, len);
}

HIRSEL_ABI_TEXT

// ============================================================================
// Frozen Wayland Client C ABI declarations (libwayland-client.so.0)
// ============================================================================

struct wl_proxy;
struct wl_display;
struct wl_event_queue;

struct wl_message {
    const char *name;
    const char *signature;
    const struct wl_interface **types;
};

struct wl_interface {
    const char *name;
    int version;
    int method_count;
    const struct wl_message *methods;
    int event_count;
    const struct wl_message *events;
};

extern const struct wl_interface wl_display_interface;
extern const struct wl_interface wl_registry_interface;
extern const struct wl_interface wl_compositor_interface;
extern const struct wl_interface wl_subcompositor_interface;
extern const struct wl_interface wl_surface_interface;
extern const struct wl_interface wl_subsurface_interface;
extern const struct wl_interface wl_seat_interface;
extern const struct wl_interface wl_pointer_interface;
extern const struct wl_interface wl_keyboard_interface;
extern const struct wl_interface wl_callback_interface;
extern const struct wl_interface wl_output_interface;
extern const struct wl_interface wl_data_device_manager_interface;
extern const struct wl_interface wl_data_device_interface;
extern const struct wl_interface wl_data_source_interface;
extern const struct wl_interface wl_data_offer_interface;

extern struct wl_display *wl_display_connect(const char *name);
extern void wl_display_disconnect(struct wl_display *display);
extern int wl_display_get_fd(struct wl_display *display);
extern int wl_display_get_error(struct wl_display *display);
extern int wl_display_dispatch_pending(struct wl_display *display);
extern int wl_display_flush(struct wl_display *display);
extern int wl_display_roundtrip(struct wl_display *display);
extern int wl_display_prepare_read(struct wl_display *display);
extern void wl_display_cancel_read(struct wl_display *display);
extern int wl_display_read_events(struct wl_display *display);

extern struct wl_proxy *wl_proxy_marshal_flags(
    struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *interface, uint32_t version, uint32_t flags, ...);
extern int wl_proxy_add_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data);
extern void wl_proxy_destroy(struct wl_proxy *proxy);
extern uint32_t wl_proxy_get_version(struct wl_proxy *proxy);

#define WL_MARSHAL_FLAG_DESTROY (1u << 0)

static void destroy_proxy_req(struct wl_proxy *p, uint32_t opcode, uint32_t min_ver) {
    if (!p) return;
    uint32_t ver = wl_proxy_get_version(p);
    if (ver >= min_ver) {
        wl_proxy_marshal_flags(p, opcode, NULL, ver, WL_MARSHAL_FLAG_DESTROY);
    } else {
        wl_proxy_destroy(p);
    }
}

// ============================================================================
// Frozen XKBCommon C ABI declarations (libxkbcommon.so.0)
// ============================================================================

struct xkb_context;
struct xkb_keymap;
struct xkb_state;
struct xkb_compose_table;
struct xkb_compose_state;

extern struct xkb_context *xkb_context_new(uint32_t flags);
extern void xkb_context_unref(struct xkb_context *ctx);
extern struct xkb_keymap *xkb_keymap_new_from_string(
    struct xkb_context *ctx, const char *str, uint32_t format, uint32_t flags);
extern void xkb_keymap_unref(struct xkb_keymap *km);
extern struct xkb_state *xkb_state_new(struct xkb_keymap *km);
extern void xkb_state_unref(struct xkb_state *st);
extern uint32_t xkb_state_update_mask(
    struct xkb_state *st, uint32_t dep_mods, uint32_t lat_mods,
    uint32_t lock_mods, uint32_t dep_layout, uint32_t lat_layout, uint32_t lock_layout);
extern uint32_t xkb_state_key_get_one_sym(struct xkb_state *st, uint32_t key);
extern uint32_t xkb_state_key_get_utf32(struct xkb_state *st, uint32_t key);
extern struct xkb_compose_table *xkb_compose_table_new_from_locale(
    struct xkb_context *ctx, const char *locale, uint32_t flags);
extern void xkb_compose_table_unref(struct xkb_compose_table *t);
extern struct xkb_compose_state *xkb_compose_state_new(struct xkb_compose_table *t, uint32_t flags);
extern void xkb_compose_state_unref(struct xkb_compose_state *s);
extern int xkb_compose_state_feed(struct xkb_compose_state *s, uint32_t sym);
extern void xkb_compose_state_reset(struct xkb_compose_state *s);
extern int xkb_compose_state_get_status(struct xkb_compose_state *s);
extern uint32_t xkb_compose_state_get_one_sym(struct xkb_compose_state *s);
extern uint32_t xkb_keysym_to_utf32(uint32_t keysym);
extern uint32_t xkb_keymap_mod_get_index(struct xkb_keymap *km, const char *name);
extern int xkb_keymap_key_repeats(struct xkb_keymap *km, uint32_t key);
extern uint32_t xkb_keymap_num_layouts(struct xkb_keymap *km);
extern int xkb_keymap_key_get_syms_by_level(
    struct xkb_keymap *km, uint32_t key, uint32_t layout, uint32_t level, const uint32_t **syms_out);

// ============================================================================
// Static xdg-shell + wp-fractional-scale protocol definitions (zero unprefixed globals!)
// ============================================================================

static const struct wl_interface *xdg_types_none[] = { NULL, NULL, NULL, NULL };

static const struct wl_interface xdg_surface_iface;
static const struct wl_interface xdg_toplevel_iface;

static const struct wl_interface *xdg_wm_base_get_xdg_surface_types[] = {
    &xdg_surface_iface, NULL
};
static const struct wl_message xdg_wm_base_requests[] = {
    { "destroy", "", xdg_types_none },
    { "create_positioner", "n", xdg_types_none },
    { "get_xdg_surface", "no", xdg_wm_base_get_xdg_surface_types },
    { "pong", "u", xdg_types_none },
};
static const struct wl_message xdg_wm_base_events[] = {
    { "ping", "u", xdg_types_none },
};
static const struct wl_interface xdg_wm_base_iface = {
    "xdg_wm_base", 6, 4, xdg_wm_base_requests, 1, xdg_wm_base_events
};

static const struct wl_interface *xdg_surface_get_toplevel_types[] = {
    &xdg_toplevel_iface
};
static const struct wl_message xdg_surface_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_toplevel", "n", xdg_surface_get_toplevel_types },
    { "get_popup", "n?oo", xdg_types_none },
    { "set_window_geometry", "iiii", xdg_types_none },
    { "ack_configure", "u", xdg_types_none },
};
static const struct wl_message xdg_surface_events[] = {
    { "configure", "u", xdg_types_none },
};
static const struct wl_interface xdg_surface_iface = {
    "xdg_surface", 6, 5, xdg_surface_requests, 1, xdg_surface_events
};

static const struct wl_message xdg_toplevel_requests[] = {
    { "destroy", "", xdg_types_none },
    { "set_parent", "?o", xdg_types_none },
    { "set_title", "s", xdg_types_none },
    { "set_app_id", "s", xdg_types_none },
    { "show_window_menu", "ouii", xdg_types_none },
    { "move", "ou", xdg_types_none },
    { "resize", "ouu", xdg_types_none },
    { "set_max_size", "ii", xdg_types_none },
    { "set_min_size", "ii", xdg_types_none },
    { "set_maximized", "", xdg_types_none },
    { "unset_maximized", "", xdg_types_none },
    { "set_fullscreen", "?o", xdg_types_none },
    { "unset_fullscreen", "", xdg_types_none },
    { "set_minimized", "", xdg_types_none },
};
enum {
    TL_SET_TITLE = 2, TL_SHOW_WINDOW_MENU = 4, TL_MOVE = 5, TL_RESIZE = 6, TL_SET_MIN_SIZE = 8,
    TL_SET_MAXIMIZED = 9, TL_UNSET_MAXIMIZED = 10, TL_SET_FULLSCREEN = 11, TL_UNSET_FULLSCREEN = 12,
    TL_SET_MINIMIZED = 13,
};
static const struct wl_message xdg_toplevel_events[] = {
    { "configure", "iia", xdg_types_none },
    { "close", "", xdg_types_none },
    { "configure_bounds", "4ii", xdg_types_none },
    { "wm_capabilities", "5a", xdg_types_none },
};
static const struct wl_interface xdg_toplevel_iface = {
    "xdg_toplevel", 6, 14, xdg_toplevel_requests, 4, xdg_toplevel_events
};

// Static zxdg_decoration_manager_v1 protocol definitions: asks the compositor to draw the title
// bar and borders. Where it is missing (GNOME), the window is client-decorated.
static const struct wl_interface zxdg_toplevel_decoration_v1_iface;
static const struct wl_interface *zxdg_deco_mgr_get_types[] = {
    &zxdg_toplevel_decoration_v1_iface, &xdg_toplevel_iface
};
static const struct wl_message zxdg_deco_mgr_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_toplevel_decoration", "no", zxdg_deco_mgr_get_types },
};
static const struct wl_interface zxdg_decoration_manager_v1_iface = {
    "zxdg_decoration_manager_v1", 1, 2, zxdg_deco_mgr_requests, 0, NULL
};
static const struct wl_message zxdg_deco_requests[] = {
    { "destroy", "", xdg_types_none },
    { "set_mode", "u", xdg_types_none },
    { "unset_mode", "", xdg_types_none },
};
static const struct wl_message zxdg_deco_events[] = {
    { "configure", "u", xdg_types_none },
};
static const struct wl_interface zxdg_toplevel_decoration_v1_iface = {
    "zxdg_toplevel_decoration_v1", 1, 3, zxdg_deco_requests, 1, zxdg_deco_events
};
#define DECO_CLIENT_SIDE 1u
#define DECO_SERVER_SIDE 2u

static const struct wl_interface wp_fractional_scale_v1_iface;
static const struct wl_interface *wp_frac_mgr_get_types[] = {
    &wp_fractional_scale_v1_iface, NULL
};
static const struct wl_message wp_frac_mgr_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_fractional_scale", "no", wp_frac_mgr_get_types },
};
static const struct wl_interface wp_fractional_scale_manager_v1_iface = {
    "wp_fractional_scale_manager_v1", 1, 2, wp_frac_mgr_requests, 0, NULL
};
static const struct wl_message wp_frac_requests[] = {
    { "destroy", "", xdg_types_none },
};
static const struct wl_message wp_frac_events[] = {
    { "preferred_scale", "u", xdg_types_none },
};
static const struct wl_interface wp_fractional_scale_v1_iface = {
    "wp_fractional_scale_v1", 1, 1, wp_frac_requests, 1, wp_frac_events
};

static const struct wl_message wp_viewport_requests[] = {
    { "destroy", "", xdg_types_none },
    { "set_source", "ffff", xdg_types_none },
    { "set_destination", "ii", xdg_types_none },
};
static const struct wl_interface wp_viewport_iface = {
    "wp_viewport", 1, 3, wp_viewport_requests, 0, NULL
};
static const struct wl_interface *wp_viewporter_get_types[] = { &wp_viewport_iface, NULL };
static const struct wl_message wp_viewporter_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_viewport", "no", wp_viewporter_get_types },
};
static const struct wl_interface wp_viewporter_iface = {
    "wp_viewporter", 1, 2, wp_viewporter_requests, 0, NULL
};

// Static wp_cursor_shape_v1 protocol definitions (zero unprefixed globals).
static const struct wl_interface wp_cursor_shape_device_v1_iface;
static const struct wl_interface *wp_cursor_mgr_get_ptr_types[] = {
    &wp_cursor_shape_device_v1_iface, NULL
};
static const struct wl_message wp_cursor_mgr_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_pointer", "no", wp_cursor_mgr_get_ptr_types },
    { "get_tablet_tool_v2", "no", xdg_types_none },
};
static const struct wl_interface wp_cursor_shape_manager_v1_iface = {
    "wp_cursor_shape_manager_v1", 1, 3, wp_cursor_mgr_requests, 0, NULL
};
static const struct wl_message wp_cursor_dev_requests[] = {
    { "destroy", "", xdg_types_none },
    { "set_shape", "uu", xdg_types_none },
};
static const struct wl_interface wp_cursor_shape_device_v1_iface = {
    "wp_cursor_shape_device_v1", 1, 2, wp_cursor_dev_requests, 0, NULL
};

// Static zwp_text_input_v3 protocol definitions (zero unprefixed globals).
static const struct wl_interface zwp_text_input_v3_iface;
static const struct wl_interface *zwp_ti_mgr_get_types[] = {
    &zwp_text_input_v3_iface, NULL
};
static const struct wl_message zwp_ti_mgr_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_text_input", "no", zwp_ti_mgr_get_types },
};
static const struct wl_interface zwp_text_input_manager_v3_iface = {
    "zwp_text_input_manager_v3", 1, 2, zwp_ti_mgr_requests, 0, NULL
};
static const struct wl_message zwp_ti_requests[] = {
    { "destroy", "", xdg_types_none },
    { "enable", "", xdg_types_none },
    { "disable", "", xdg_types_none },
    { "set_surrounding_text", "sii", xdg_types_none },
    { "set_text_change_cause", "u", xdg_types_none },
    { "set_content_type", "uu", xdg_types_none },
    { "set_cursor_rectangle", "iiii", xdg_types_none },
    { "commit", "", xdg_types_none },
};
static const struct wl_interface *zwp_ti_enter_types[] = { NULL };
static const struct wl_message zwp_ti_events[] = {
    { "enter", "o", zwp_ti_enter_types },
    { "leave", "o", zwp_ti_enter_types },
    { "preedit_string", "?sii", xdg_types_none },
    { "commit_string", "?s", xdg_types_none },
    { "delete_surrounding_text", "uu", xdg_types_none },
    { "done", "u", xdg_types_none },
};
static const struct wl_interface zwp_text_input_v3_iface = {
    "zwp_text_input_v3", 1, 8, zwp_ti_requests, 6, zwp_ti_events
};

// xdg_activation_v1: only `activate` is sent, with the token a notification click carried.
static const struct wl_interface xdg_activation_token_v1_iface;
static const struct wl_interface *xdg_activation_get_token_types[] = { &xdg_activation_token_v1_iface };
static const struct wl_interface *xdg_activation_activate_types[] = { NULL, NULL };
static const struct wl_interface *xdg_activation_token_serial_types[] = { NULL, NULL };
static const struct wl_interface *xdg_activation_token_surface_types[] = { NULL };
static const struct wl_message xdg_activation_requests[] = {
    { "destroy", "", xdg_types_none },
    { "get_activation_token", "n", xdg_activation_get_token_types },
    { "activate", "so", xdg_activation_activate_types },
};
static const struct wl_interface xdg_activation_v1_iface = {
    "xdg_activation_v1", 1, 3, xdg_activation_requests, 0, NULL
};
static const struct wl_message xdg_activation_token_requests[] = {
    { "set_serial", "uo", xdg_activation_token_serial_types },
    { "set_app_id", "s", xdg_types_none },
    { "set_surface", "o", xdg_activation_token_surface_types },
    { "commit", "", xdg_types_none },
    { "destroy", "", xdg_types_none },
};
static const struct wl_message xdg_activation_token_events[] = {
    { "done", "s", xdg_types_none },
};
static const struct wl_interface xdg_activation_token_v1_iface = {
    "xdg_activation_token_v1", 1, 5, xdg_activation_token_requests, 1, xdg_activation_token_events
};

// libwayland's own interfaces live in its shared library, so their addresses are known only
// at run time: a static table naming one would need an absolute relocation.
static const struct wl_interface wp_presentation_feedback_iface;
static const struct wl_interface *wp_presentation_feedback_types[] = { NULL, &wp_presentation_feedback_iface };
static const struct wl_message wp_presentation_requests[] = {
    { "destroy", "", xdg_types_none },
    { "feedback", "on", wp_presentation_feedback_types },
};
static const struct wl_message wp_presentation_events[] = {
    { "clock_id", "u", xdg_types_none },
};
static const struct wl_interface wp_presentation_iface = {
    "wp_presentation", 1, 2, wp_presentation_requests, 1, wp_presentation_events
};
static const struct wl_interface *wp_feedback_types[7];
static const struct wl_message wp_feedback_events[] = {
    { "sync_output", "o", wp_feedback_types },
    { "presented", "uuuuuuu", &wp_feedback_types[0] },
    { "discarded", "", xdg_types_none },
};
static const struct wl_interface wp_presentation_feedback_iface = {
    "wp_presentation_feedback", 1, 0, NULL, 3, wp_feedback_events
};
#define WP_PRESENTATION_FEEDBACK 1u
#define WP_FEEDBACK_HW_COMPLETION 4u

static void bind_wayland_types(void) {
    wp_presentation_feedback_types[0] = &wl_surface_interface;
    wp_feedback_types[0] = &wl_output_interface;
    xdg_wm_base_get_xdg_surface_types[1] = &wl_surface_interface;
    wp_frac_mgr_get_types[1] = &wl_surface_interface;
    wp_cursor_mgr_get_ptr_types[1] = &wl_pointer_interface;
    zwp_ti_mgr_get_types[1] = &wl_seat_interface;
    zwp_ti_enter_types[0] = &wl_surface_interface;
    xdg_activation_activate_types[1] = &wl_surface_interface;
    xdg_activation_token_serial_types[1] = &wl_seat_interface;
    xdg_activation_token_surface_types[0] = &wl_surface_interface;
}
#define XDG_ACTIVATION_ACTIVATE 2u

// ============================================================================
// Event ring, shared Wayland connection & Linux window state
// ============================================================================

enum {
    EV_POINTER_MOVE    = 1,
    EV_POINTER_DOWN    = 2,
    EV_POINTER_UP      = 3,
    EV_POINTER_WHEEL   = 4,
    EV_POINTER_LEAVE   = 5,
    EV_KEY_DOWN        = 6,
    EV_KEY_UP          = 7,
    EV_RESIZE          = 8,
    EV_SCALE           = 9,
    EV_FRAME_TICK      = 10,
    EV_CLOSE_REQ       = 11,
    EV_FOCUS           = 12,
    EV_IME_PREEDIT     = 13,
    EV_IME_COMMIT      = 14,
    EV_WINDOW_STATE    = 15,
    EV_WAKE_SOURCE     = 16,
    EV_POINTER_LIFT    = 17,
    EV_CLIPBOARD_PASTE = 37,
    EV_IME_DELETE      = 38,
};

enum {
    CLIP_PASTE_OK        = 0,
    CLIP_PASTE_EMPTY     = 1,
    CLIP_PASTE_TOO_LARGE = 2,
    CLIP_PASTE_FAILED    = 3,
};

// Error codes written to out_meta_ptr[0] when hlinw_open returns NULL.
enum {
    WIN_OPEN_ERR_NO_WAYLAND_DISPLAY  = 1,
    WIN_OPEN_ERR_NO_RUNTIME_DIR      = 2,
    WIN_OPEN_ERR_CONNECT_FAILED      = 3,
    WIN_OPEN_ERR_MISSING_COMPOSITOR  = 4,
    WIN_OPEN_ERR_MISSING_XDG_WM_BASE = 5,
    WIN_OPEN_ERR_SURFACE_FAILED      = 6,
    WIN_OPEN_ERR_WAKE_FD_FAILED      = 7,
    WIN_OPEN_ERR_OOM                 = 8,
};

// EV_WINDOW_STATE a0 bits (ui_core.window).
#define WIN_MAXIMIZED       1u
#define WIN_FULLSCREEN      2u
#define WIN_SYSTEM_TITLEBAR 4u

// hlinw_window_command commands (ui_core.window).
enum {
    CMD_MINIMIZE = 1,
    CMD_TOGGLE_MAXIMIZE = 2,
    CMD_ENTER_FULLSCREEN = 3,
    CMD_EXIT_FULLSCREEN = 4,
    CMD_BEGIN_MOVE = 5,
    CMD_WINDOW_MENU = 6,
    CMD_INTEGRATED_TITLEBAR_ON = 7,
    CMD_INTEGRATED_TITLEBAR_OFF = 8,
    CMD_TITLEBAR_DOUBLE_CLICK = 9,
};

// ui_core.root key codes and modifier bits.
#define MOD_SHIFT 1u
#define MOD_CTRL  2u
#define MOD_ALT   4u
#define MOD_META  8u
#define XKB_MOD_INVALID 0xffffffffu

#define XKB_COMPOSE_NOTHING   0
#define XKB_COMPOSE_COMPOSING 1
#define XKB_COMPOSE_COMPOSED  2
#define XKB_COMPOSE_CANCELLED 3

// Presses within this time and distance of the previous one count as a double or triple click.
#define MULTI_CLICK_MS 400u
#define MULTI_CLICK_SLOP 4.0f

// A client-decorated window is resized by pressing within this many pixels of its edge.
#define RESIZE_MARGIN 6.0f
// One wheel notch scrolls this many pixels (about three lines of text).
#define WHEEL_NOTCH_PX 48.0f

#define RING_CAP 256u
#define EV_WORDS 8u
#define MAX_SUBLAYERS 32u
#define CLIPBOARD_LIMIT (64u * 1024u * 1024u)

#define EXTRA_FDS 3u

// Frames whose showing is asked about at a time, and the words of an answer (hlinw_presented).
#define MAX_FEEDBACK 16u
#define SHOWN_WORDS 5u

#define AXIS_SOURCE_NONE 0xffffffffu

typedef struct LinuxWinState LinuxWinState;

// A frame the compositor was asked to tell about. No proxy: a free slot.
typedef struct {
    struct wl_proxy *proxy;
    uint64_t frame;
    LinuxWinState *win;
} Feedback;

typedef struct {
    uint32_t layer_id;
    struct wl_proxy *surface;
    struct wl_proxy *subsurface;
} SublayerSlot;

typedef struct ClipBlob {
    uint32_t refs;
    uint64_t len;
    uint8_t data[];
} ClipBlob;

typedef struct DataOffer {
    struct wl_proxy *proxy;
    int best_rank; // 0 = none, 1 = text/plain, 2 = UTF8_STRING, 3 = text/plain;charset=utf-8
    int is_selection;
    int is_dnd;
    struct DataOffer *next;
} DataOffer;

typedef struct ClipSend {
    int fd;
    ClipBlob *blob;
    uint64_t offset;
    struct ClipSend *next;
} ClipSend;

typedef struct ClipRecv {
    int fd;
    LinuxWinState *win;
    uint8_t *buf;
    uint64_t len;
    uint64_t cap;
    uint64_t limit;
    struct ClipRecv *next;
} ClipRecv;

typedef struct LinuxWaylandConn {
    struct wl_display *display;
    struct wl_proxy *registry;
    struct wl_proxy *compositor;
    struct wl_proxy *subcompositor;
    struct wl_proxy *seat;
    struct wl_proxy *pointer;
    struct wl_proxy *keyboard;
    struct wl_proxy *xdg_wm_base;
    struct wl_proxy *frac_mgr;
    struct wl_proxy *viewporter;
    struct wl_proxy *cursor_mgr;
    struct wl_proxy *cursor_dev;
    struct wl_proxy *data_mgr;
    struct wl_proxy *data_dev;
    struct wl_proxy *data_src;
    struct wl_proxy *deco_mgr;
    struct wl_proxy *activation;
    struct wl_proxy *presentation;
    struct wl_proxy *ti_mgr;
    struct wl_proxy *text_input;
    uint32_t presentation_clock;

    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;
    int compose_tried;
    struct xkb_compose_state *compose_st;

    uint32_t mods; // ui_core.root MOD_* bits
    uint32_t mod_shift, mod_ctrl, mod_alt, mod_meta; // xkb modifier indices of the keymap
    uint32_t last_serial;
    uint32_t ptr_enter_serial;
    uint32_t press_serial;

    // Key repeat (wl_keyboard.repeat_info); the pump synthesizes the repeats.
    int32_t repeat_rate;     // repeats per second, 0 disables
    int32_t repeat_delay_ms;
    uint32_t repeat_key;     // evdev code of the held key, 0 when none
    uint64_t repeat_next_ms;

    // Process-wide clipboard & data offers.
    DataOffer *offers;
    DataOffer *selection_offer;
    DataOffer *dnd_offer;
    ClipBlob *clip_blob;
    int clip_self_owned;
    ClipSend *sends;
    ClipRecv *recvs;

    // Process-wide zwp_text_input_v3 double-buffered state.
    LinuxWinState *ime_win;
    int ime_preedit_active;
    char *ime_pending_preedit;
    uint32_t ime_pending_preedit_len;
    int32_t ime_preedit_c0;
    int32_t ime_preedit_c1;
    int ime_has_preedit;
    char *ime_pending_commit;
    uint32_t ime_pending_commit_len;
    int ime_has_commit;
    uint32_t ime_delete_before;
    uint32_t ime_delete_after;
    int ime_has_delete;

    // Live windows sharing this display connection.
    LinuxWinState *windows;
    uint32_t window_count;
    LinuxWinState *pointer_win;
    LinuxWinState *keyboard_win;
} LinuxWaylandConn;

struct LinuxWinState {
    LinuxWinState *next;

    struct wl_proxy *surface;
    struct wl_proxy *xdg_surface;
    struct wl_proxy *xdg_toplevel;
    struct wl_proxy *frame_cb;
    struct wl_proxy *deco;
    struct wl_proxy *frac_scale;
    struct wl_proxy *viewport;

    int wake_fd;
    int extra_fds[EXTRA_FDS]; // more descriptors to wake on (the buses), each -1 for none
    uint32_t width;
    uint32_t height;
    uint32_t pending_w;
    uint32_t pending_h;
    uint32_t scale_x120;
    float pointer_x;
    float pointer_y;
    int configured;

    // Window state reported by the compositor, and what was last sent as EV_WINDOW_STATE.
    uint32_t pending_state;
    uint32_t win_state;
    uint32_t sent_state;
    int state_sent;
    int integrated_titlebar; // the app draws its own title bar
    int server_decorated;

    // Multi-click detection: presses of one button in quick succession at one spot.
    uint32_t click_button;
    uint32_t click_time_ms;
    float click_x;
    float click_y;
    uint32_t click_count;

    // Edge of a client-decorated window under the pointer (xdg_toplevel resize_edge), or 0.
    uint32_t resize_edge;
    uint32_t app_cursor;

    // Scroll deltas of the wl_pointer frame being received.
    float axis_px[2];
    int32_t axis_v120[2];
    int32_t axis_discrete[2];
    uint32_t axis_source;
    int axis_pending;
    int axis_stopped;
    uint32_t axis_time_ms;

    uint32_t ring[RING_CAP * EV_WORDS];
    uint8_t *ring_payload[RING_CAP];
    uint32_t ring_payload_len[RING_CAP];
    uint32_t ring_head;
    uint32_t ring_count;

    uint8_t *delivered_payload[RING_CAP];
    uint32_t delivered_payload_len[RING_CAP];
    uint32_t delivered_count;

    Feedback feedback[MAX_FEEDBACK];
    uint64_t expected; // the frame last asked about
    uint64_t shown[MAX_FEEDBACK * SHOWN_WORDS];
    uint32_t shown_count;
    // The last frame that the display timed: when, and at which refresh.
    uint64_t vblank_ns, vblank_seq, period_us;

    SublayerSlot sublayers[MAX_SUBLAYERS];
    uint32_t sublayer_count;
};

static LinuxWaylandConn g_wl;

static inline uint32_t f32_bits(float v) {
    uint32_t b = 0;
    memcpy(&b, &v, sizeof(b));
    return b;
}

static LinuxWinState *find_window_by_surface(struct wl_proxy *surf) {
    if (!surf) return NULL;
    for (LinuxWinState *w = g_wl.windows; w; w = w->next) {
        if (w->surface == surf) return w;
    }
    return NULL;
}

static void clear_delivered_payloads(LinuxWinState *st) {
    for (uint32_t i = 0u; i < st->delivered_count; i++) {
        free(st->delivered_payload[i]);
        st->delivered_payload[i] = NULL;
        st->delivered_payload_len[i] = 0u;
    }
    st->delivered_count = 0u;
}

static void push_event_owned_payload(
    LinuxWinState *st, uint32_t kind, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
    uint8_t *payload, uint32_t payload_len)
{
    if (!st) {
        free(payload);
        return;
    }
    if (st->ring_count >= RING_CAP) {
        free(st->ring_payload[st->ring_head]);
        st->ring_payload[st->ring_head] = NULL;
        st->ring_payload_len[st->ring_head] = 0u;
        st->ring_head = (st->ring_head + 1u) % RING_CAP;
        st->ring_count -= 1u;
    }
    uint32_t slot = (st->ring_head + st->ring_count) % RING_CAP;
    uint32_t *dst = &st->ring[slot * EV_WORDS];
    dst[0] = kind;
    dst[1] = a0;
    dst[2] = a1;
    dst[3] = a2;
    dst[4] = a3;
    dst[5] = 0;
    dst[6] = 0;
    dst[7] = 0;
    st->ring_payload[slot] = payload;
    st->ring_payload_len[slot] = payload ? payload_len : 0u;
    st->ring_count += 1u;
}

static void push_event(LinuxWinState *st, uint32_t kind, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    push_event_owned_payload(st, kind, a0, a1, a2, a3, NULL, 0u);
}

static void push_event_payload(
    LinuxWinState *st, uint32_t kind, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
    const uint8_t *data, uint32_t len)
{
    uint8_t *copy = NULL;
    if (data && len > 0u) {
        copy = (uint8_t *)malloc(len);
        if (!copy) {
            push_event_owned_payload(st, kind, a0, a1, a2, a3, NULL, 0u);
            return;
        }
        memcpy(copy, data, len);
    }
    push_event_owned_payload(st, kind, a0, a1, a2, a3, copy, len);
}

// Gives the record last pushed the compositor's time of the event.
static void note_time(LinuxWinState *st, uint32_t ms) {
    if (!st || st->ring_count == 0u) return;
    st->ring[((st->ring_head + st->ring_count - 1u) % RING_CAP) * EV_WORDS + 6u] = ms;
}

// ============================================================================
// SIGPIPE-safe write (uses pthread_sigmask/sigtimedwait without mutating
// process-global signal disposition; all symbols admitted by FFI-3).
// ============================================================================

static ssize_t write_nosigpipe(int fd, const void *buf, size_t len) {
    sigset_t pipe_set, old_set, pend_before;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    int masked = (pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set) == 0);
    int was_pending = 0;
    if (masked && sigpending(&pend_before) == 0 && sigismember(&pend_before, SIGPIPE) == 1) {
        was_pending = 1;
    }
    ssize_t r;
    do {
        r = write(fd, buf, len);
    } while (r < 0 && errno == EINTR);
    int saved = errno;
    if (masked) {
        if (r < 0 && saved == EPIPE && !was_pending) {
            struct timespec zero = { 0, 0 };
            (void)sigtimedwait(&pipe_set, NULL, &zero);
        }
        (void)pthread_sigmask(SIG_SETMASK, &old_set, NULL);
    }
    errno = saved;
    return r;
}

static ClipBlob *clip_blob_new(const uint8_t *data, uint64_t len) {
    ClipBlob *b = (ClipBlob *)malloc(sizeof(ClipBlob) + (size_t)len + 1u);
    if (!b) return NULL;
    b->refs = 1u;
    b->len = len;
    if (len > 0u && data) memcpy(b->data, data, (size_t)len);
    b->data[len] = 0;
    return b;
}

static ClipBlob *clip_blob_ref(ClipBlob *b) {
    if (b) b->refs += 1u;
    return b;
}

static void clip_blob_unref(ClipBlob *b) {
    if (!b) return;
    if (b->refs <= 1u) {
        free(b);
    } else {
        b->refs -= 1u;
    }
}

// --- Wayland listeners ---

static void on_wm_ping(void *data, struct wl_proxy *wm, uint32_t serial) {
    (void)data;
    wl_proxy_marshal_flags(wm, 3u, NULL, wl_proxy_get_version(wm), 0u, serial);
}
static void (*wm_base_listener[])(void) = { (void (*)(void))on_wm_ping };

// The buffer holds scaled pixels, so the surface's logical size has to be said.
static void fit_viewport(LinuxWinState *st) {
    if (st->viewport) {
        // wp_viewport.set_destination (opcode 2)
        wl_proxy_marshal_flags(st->viewport, 2u, NULL, 1u, 0u, (int32_t)st->width, (int32_t)st->height);
    }
}

static void emit_window_state(LinuxWinState *st);
static void update_resize_edge(LinuxWinState *st);

static void on_xdg_surface_configure(void *data, struct wl_proxy *xs, uint32_t serial) {
    LinuxWinState *st = (LinuxWinState *)data;
    wl_proxy_marshal_flags(xs, 4u, NULL, wl_proxy_get_version(xs), 0u, serial);
    st->configured = 1;
    // Emit one coalesced resize event per xdg_surface.configure commit.
    if (st->pending_w > 0u && st->pending_h > 0u &&
        (st->pending_w != st->width || st->pending_h != st->height))
    {
        st->width = st->pending_w;
        st->height = st->pending_h;
        fit_viewport(st);
        push_event(st, EV_RESIZE, st->width, st->height, 0, 0);
    }
    st->pending_w = 0u;
    st->pending_h = 0u;
    st->win_state = st->pending_state;
    emit_window_state(st);
    update_resize_edge(st);
}
static void (*xdg_surface_listener[])(void) = { (void (*)(void))on_xdg_surface_configure };

// The window state the app sees: what the compositor reported plus who draws the title bar.
static void emit_window_state(LinuxWinState *st) {
    uint32_t bits = st->win_state | (st->server_decorated ? WIN_SYSTEM_TITLEBAR : 0u);
    if (st->state_sent && bits == st->sent_state) return;
    st->state_sent = 1;
    st->sent_state = bits;
    push_event(st, EV_WINDOW_STATE, bits, 0, 0, 0);
}

struct wl_array {
    size_t size;
    size_t alloc;
    void *data;
};

static void on_toplevel_configure(void *data, struct wl_proxy *tl, int32_t w, int32_t h, struct wl_array *states) {
    (void)tl;
    LinuxWinState *st = (LinuxWinState *)data;
    if (w > 0 && h > 0) {
        st->pending_w = (uint32_t)w;
        st->pending_h = (uint32_t)h;
    }
    uint32_t bits = 0u;
    if (states && states->data) {
        const uint32_t *v = (const uint32_t *)states->data;
        size_t n = states->size / sizeof(uint32_t);
        for (size_t i = 0; i < n; i++) {
            if (v[i] == 1u) bits |= WIN_MAXIMIZED;       // xdg_toplevel.state.maximized
            else if (v[i] == 2u) bits |= WIN_FULLSCREEN; // xdg_toplevel.state.fullscreen
        }
    }
    st->pending_state = bits;
}
static void on_toplevel_close(void *data, struct wl_proxy *tl) {
    (void)tl;
    LinuxWinState *st = (LinuxWinState *)data;
    push_event(st, EV_CLOSE_REQ, 0, 0, 0, 0);
}
static void on_toplevel_bounds(void *data, struct wl_proxy *tl, int32_t w, int32_t h) {
    (void)data; (void)tl; (void)w; (void)h;
}
static void on_toplevel_caps(void *data, struct wl_proxy *tl, void *caps) {
    (void)data; (void)tl; (void)caps;
}
static void (*xdg_toplevel_listener[])(void) = {
    (void (*)(void))on_toplevel_configure,
    (void (*)(void))on_toplevel_close,
    (void (*)(void))on_toplevel_bounds,
    (void (*)(void))on_toplevel_caps,
};

static void on_deco_configure(void *data, struct wl_proxy *deco, uint32_t mode) {
    (void)deco;
    LinuxWinState *st = (LinuxWinState *)data;
    st->server_decorated = (mode == DECO_SERVER_SIDE);
    if (st->configured) emit_window_state(st);
}
static void (*deco_listener[])(void) = { (void (*)(void))on_deco_configure };

// Asks for the decoration mode the app wants; the compositor answers with the one it grants.
static void request_decoration_mode(LinuxWinState *st) {
    if (!st->deco) return;
    // zxdg_toplevel_decoration_v1.set_mode (opcode 1)
    wl_proxy_marshal_flags(st->deco, 1u, NULL, 1u, 0u,
                           st->integrated_titlebar ? DECO_CLIENT_SIDE : DECO_SERVER_SIDE);
}

static void on_frac_scale(void *data, struct wl_proxy *fs, uint32_t scale) {
    (void)fs;
    LinuxWinState *st = (LinuxWinState *)data;
    if (scale > 0 && scale != st->scale_x120) {
        st->scale_x120 = scale;
        push_event(st, EV_SCALE, scale, 0, 0, 0);
    }
}
static void (*frac_scale_listener[])(void) = { (void (*)(void))on_frac_scale };

// wp_cursor_shape_device_v1.shape of a ui_core.style cursor kind:
// 0 default, 1 pointer, 2 text, 3 col-resize, 4 row-resize, 5 grab.
static uint32_t app_cursor_shape(uint32_t kind) {
    switch (kind) {
        case 1u: return 4u;  // pointer
        case 2u: return 9u;  // text
        case 3u: return 30u; // col_resize
        case 4u: return 31u; // row_resize
        case 5u: return 16u; // grab
        default: return 1u;  // default
    }
}

// wp_cursor_shape_device_v1.shape of an xdg_toplevel.resize_edge.
static uint32_t edge_cursor_shape(uint32_t edge) {
    switch (edge) {
        case 1u: return 19u;  // top: n_resize
        case 2u: return 22u;  // bottom: s_resize
        case 4u: return 25u;  // left: w_resize
        case 8u: return 18u;  // right: e_resize
        case 5u: return 21u;  // top_left: nw_resize
        case 9u: return 20u;  // top_right: ne_resize
        case 6u: return 24u;  // bottom_left: sw_resize
        case 10u: return 23u; // bottom_right: se_resize
        default: return 1u;
    }
}

static void apply_cursor(LinuxWinState *st) {
    if (!g_wl.cursor_dev || !st) return;
    if (g_wl.pointer_win && g_wl.pointer_win != st) return;
    uint32_t shape = st->resize_edge ? edge_cursor_shape(st->resize_edge) : app_cursor_shape(st->app_cursor);
    // wp_cursor_shape_device_v1.set_shape (opcode 1)
    wl_proxy_marshal_flags(g_wl.cursor_dev, 1u, NULL, 1u, 0u, g_wl.ptr_enter_serial, shape);
}

// The compositor resizes a window it decorates. One the app decorates is resized from its
// edges here, since nothing else would.
static void update_resize_edge(LinuxWinState *st) {
    uint32_t edge = 0u;
    if (!st->server_decorated && (st->win_state & (WIN_MAXIMIZED | WIN_FULLSCREEN)) == 0u) {
        // Corners reach further along each edge, so they are easy to hit.
        float corner = RESIZE_MARGIN * 3.0f;
        float w = (float)st->width, h = (float)st->height;
        float x = st->pointer_x, y = st->pointer_y;
        int near_l = x < RESIZE_MARGIN, near_r = x >= w - RESIZE_MARGIN;
        int near_t = y < RESIZE_MARGIN, near_b = y >= h - RESIZE_MARGIN;
        if (near_l || near_r || near_t || near_b) {
            if (y < corner && (near_l || near_r || near_t)) edge |= 1u;
            else if (y >= h - corner && (near_l || near_r || near_b)) edge |= 2u;
            if (x < corner && (near_t || near_b || near_l)) edge |= 4u;
            else if (x >= w - corner && (near_t || near_b || near_r)) edge |= 8u;
        }
    }
    if (edge != st->resize_edge) {
        st->resize_edge = edge;
        apply_cursor(st);
    }
}

static void on_ptr_enter(void *data, struct wl_proxy *p, uint32_t serial, struct wl_proxy *s, int32_t sx, int32_t sy) {
    (void)data; (void)p;
    g_wl.last_serial = serial;
    g_wl.ptr_enter_serial = serial;
    LinuxWinState *st = find_window_by_surface(s);
    g_wl.pointer_win = st;
    if (!st) return;
    st->pointer_x = (float)sx / 256.0f;
    st->pointer_y = (float)sy / 256.0f;
    // The cursor is undefined on entry until the client sets one.
    st->resize_edge = 0u;
    update_resize_edge(st);
    if (st->resize_edge == 0u) apply_cursor(st);
    push_event(st, EV_POINTER_MOVE, f32_bits(st->pointer_x), f32_bits(st->pointer_y), 0, 0);
}
static void on_ptr_leave(void *data, struct wl_proxy *p, uint32_t serial, struct wl_proxy *s) {
    (void)data; (void)p; (void)serial;
    LinuxWinState *st = find_window_by_surface(s);
    if (!st) st = g_wl.pointer_win;
    if (st) push_event(st, EV_POINTER_LEAVE, 0, 0, 0, 0);
    if (g_wl.pointer_win == st) g_wl.pointer_win = NULL;
}
static void on_ptr_motion(void *data, struct wl_proxy *p, uint32_t t, int32_t sx, int32_t sy) {
    (void)data; (void)p;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st) return;
    st->pointer_x = (float)sx / 256.0f;
    st->pointer_y = (float)sy / 256.0f;
    update_resize_edge(st);
    push_event(st, EV_POINTER_MOVE, f32_bits(st->pointer_x), f32_bits(st->pointer_y), 0, 0);
    note_time(st, t);
}
static void on_ptr_button(void *data, struct wl_proxy *p, uint32_t serial, uint32_t t, uint32_t btn, uint32_t state) {
    (void)data; (void)p;
    g_wl.last_serial = serial;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st) return;
    // evdev BTN_LEFT / BTN_RIGHT / BTN_MIDDLE -> ui_core buttons 0 / 1 / 2; others are not forwarded.
    uint32_t mapped;
    if (btn == 0x110u) mapped = 0u;
    else if (btn == 0x111u) mapped = 1u;
    else if (btn == 0x112u) mapped = 2u;
    else return;
    if (state) {
        g_wl.press_serial = serial;
        if (mapped == 0u && st->resize_edge && st->xdg_toplevel && g_wl.seat) {
            // The compositor takes the pointer for the resize; the app never sees this press.
            wl_proxy_marshal_flags(st->xdg_toplevel, TL_RESIZE, NULL, wl_proxy_get_version(st->xdg_toplevel), 0u,
                                   g_wl.seat, serial, st->resize_edge);
            return;
        }
        float dx = st->pointer_x - st->click_x, dy = st->pointer_y - st->click_y;
        int again = st->click_count > 0u && mapped == st->click_button && t - st->click_time_ms <= MULTI_CLICK_MS
            && dx >= -MULTI_CLICK_SLOP && dx <= MULTI_CLICK_SLOP && dy >= -MULTI_CLICK_SLOP && dy <= MULTI_CLICK_SLOP;
        st->click_count = again ? st->click_count + 1u : 1u;
        st->click_button = mapped;
        st->click_time_ms = t;
        st->click_x = st->pointer_x;
        st->click_y = st->pointer_y;
        // Pointer events carry the held modifiers in the low byte of a3 and, for a press, the click count above it.
        push_event(st, EV_POINTER_DOWN, f32_bits(st->pointer_x), f32_bits(st->pointer_y), mapped, g_wl.mods | (st->click_count << 8));
        note_time(st, t);
        return;
    }
    push_event(st, EV_POINTER_UP, f32_bits(st->pointer_x), f32_bits(st->pointer_y), mapped, g_wl.mods);
    note_time(st, t);
}

// The record last pushed has the modifiers held in its sixth word, the event's time in its
// seventh and whether fingers made it in its last.
static void note_axis(LinuxWinState *st, int finger) {
    if (!st || st->ring_count == 0u) return;
    uint32_t *ev = &st->ring[((st->ring_head + st->ring_count - 1u) % RING_CAP) * EV_WORDS];
    ev[5] = g_wl.mods;
    ev[6] = st->axis_time_ms;
    ev[7] = finger ? 1u : 0u;
}

// Emits the scroll of one wl_pointer frame. ui_core moves content by the delta (positive dy
// shows what is above), the opposite sign of a Wayland axis value.
static void flush_axis(LinuxWinState *st) {
    if (!st || (!st->axis_pending && !st->axis_stopped)) return;
    int stopped = st->axis_stopped, finger = st->axis_source == 1u;
    float d[2];
    // wl_pointer.axis_source: 0 wheel, 1 finger, 2 continuous, 3 wheel_tilt.
    int wheel = (st->axis_source == 0u || st->axis_source == 3u);
    for (int a = 0; a < 2; a++) {
        float px = st->axis_px[a];
        if (wheel) {
            // A wheel reports notches; its axis value is in an arbitrary unit (15 per notch from libinput).
            if (st->axis_v120[a] != 0) px = (float)st->axis_v120[a] / 120.0f * WHEEL_NOTCH_PX;
            else if (st->axis_discrete[a] != 0) px = (float)st->axis_discrete[a] * WHEEL_NOTCH_PX;
            else px = px / 15.0f * WHEEL_NOTCH_PX;
        }
        d[a] = -px;
        st->axis_px[a] = 0.0f;
        st->axis_v120[a] = 0;
        st->axis_discrete[a] = 0;
    }
    st->axis_pending = 0;
    st->axis_stopped = 0;
    st->axis_source = AXIS_SOURCE_NONE;
    if (d[0] != 0.0f || d[1] != 0.0f) {
        // wl_pointer.axis: 0 vertical, 1 horizontal.
        push_event(st, EV_POINTER_WHEEL, f32_bits(st->pointer_x), f32_bits(st->pointer_y), f32_bits(d[1]), f32_bits(d[0]));
        note_axis(st, finger);
    }
    // The compositor sends no momentum: what follows when fingers lift is the client's.
    if (stopped && finger) {
        push_event(st, EV_POINTER_LIFT, f32_bits(st->pointer_x), f32_bits(st->pointer_y), 0u, 0u);
        note_axis(st, 1);
    }
}
static void on_ptr_axis(void *data, struct wl_proxy *p, uint32_t t, uint32_t axis, int32_t val) {
    (void)data;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st || axis > 1u) return;
    st->axis_time_ms = t;
    st->axis_px[axis] += (float)val / 256.0f;
    st->axis_pending = 1;
    // wl_pointer.frame groups axis events since version 5; before that each one stands alone.
    if (wl_proxy_get_version(p) < 5u) flush_axis(st);
}
static void on_ptr_frame(void *data, struct wl_proxy *p) {
    (void)data; (void)p;
    flush_axis(g_wl.pointer_win);
}
static void on_ptr_axis_source(void *data, struct wl_proxy *p, uint32_t s) {
    (void)data; (void)p;
    if (g_wl.pointer_win) g_wl.pointer_win->axis_source = s;
}
static void on_ptr_axis_stop(void *data, struct wl_proxy *p, uint32_t t, uint32_t a) {
    (void)data; (void)p; (void)a;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st) return;
    st->axis_stopped = 1;
    st->axis_time_ms = t;
}
static void on_ptr_axis_discrete(void *data, struct wl_proxy *p, uint32_t a, int32_t d) {
    (void)data; (void)p;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st || a > 1u) return;
    st->axis_discrete[a] += d;
    st->axis_pending = 1;
}
static void on_ptr_axis_value120(void *data, struct wl_proxy *p, uint32_t a, int32_t d) {
    (void)data; (void)p;
    LinuxWinState *st = g_wl.pointer_win;
    if (!st || a > 1u) return;
    st->axis_v120[a] += d;
    st->axis_pending = 1;
}
static void on_ptr_axis_rel_dir(void *data, struct wl_proxy *p, uint32_t a, uint32_t d) { (void)data; (void)p; (void)a; (void)d; }
static void (*pointer_listener[])(void) = {
    (void (*)(void))on_ptr_enter,
    (void (*)(void))on_ptr_leave,
    (void (*)(void))on_ptr_motion,
    (void (*)(void))on_ptr_button,
    (void (*)(void))on_ptr_axis,
    (void (*)(void))on_ptr_frame,
    (void (*)(void))on_ptr_axis_source,
    (void (*)(void))on_ptr_axis_stop,
    (void (*)(void))on_ptr_axis_discrete,
    (void (*)(void))on_ptr_axis_value120,
    (void (*)(void))on_ptr_axis_rel_dir,
};

static uint64_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void on_kbd_keymap(void *data, struct wl_proxy *k, uint32_t fmt, int fd, uint32_t size) {
    (void)data; (void)k;
    g_wl.repeat_key = 0u;
    if (g_wl.compose_st) xkb_compose_state_reset(g_wl.compose_st);
    if (fmt != 1u || !size) {
        close(fd);
        return;
    }
    if (!g_wl.xkb_ctx) g_wl.xkb_ctx = xkb_context_new(0u);
    if (g_wl.xkb_ctx) {
        char *map = (char *)mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            if (g_wl.xkb_state) xkb_state_unref(g_wl.xkb_state);
            if (g_wl.xkb_keymap) xkb_keymap_unref(g_wl.xkb_keymap);
            g_wl.xkb_keymap = xkb_keymap_new_from_string(g_wl.xkb_ctx, map, 1u, 0u);
            g_wl.xkb_state = g_wl.xkb_keymap ? xkb_state_new(g_wl.xkb_keymap) : NULL;
            munmap(map, size);
            if (g_wl.xkb_keymap) {
                g_wl.mod_shift = xkb_keymap_mod_get_index(g_wl.xkb_keymap, "Shift");
                g_wl.mod_ctrl = xkb_keymap_mod_get_index(g_wl.xkb_keymap, "Control");
                g_wl.mod_alt = xkb_keymap_mod_get_index(g_wl.xkb_keymap, "Mod1");
                g_wl.mod_meta = xkb_keymap_mod_get_index(g_wl.xkb_keymap, "Mod4");
            }
        }
    }
    close(fd);
}
static void on_kbd_enter(void *data, struct wl_proxy *k, uint32_t s, struct wl_proxy *surf, void *keys) {
    (void)data; (void)k; (void)keys;
    g_wl.last_serial = s;
    LinuxWinState *st = find_window_by_surface(surf);
    g_wl.keyboard_win = st;
    if (st) push_event(st, EV_FOCUS, 1, 0, 0, 0);
}
static void on_kbd_leave(void *data, struct wl_proxy *k, uint32_t s, struct wl_proxy *surf) {
    (void)data; (void)k; (void)s;
    g_wl.repeat_key = 0u;
    if (g_wl.compose_st) xkb_compose_state_reset(g_wl.compose_st);
    LinuxWinState *st = find_window_by_surface(surf);
    if (!st) st = g_wl.keyboard_win;
    if (st) push_event(st, EV_FOCUS, 0, 0, 0, 0);
    if (g_wl.keyboard_win == st) g_wl.keyboard_win = NULL;
}

// A printable ASCII keysym as a ui_core.root key code (letters upper-case), or 0.
static uint32_t ascii_key(uint32_t sym) {
    if (sym >= 'a' && sym <= 'z') return sym - 'a' + 'A';
    if (sym >= 0x20u && sym < 0x7fu) return sym;
    return 0u;
}

// The ui_core.root key code (KEY_TAB = 9, KEY_LEFT = 0x125, KEY_A = 65, ...) of a key.
static uint32_t core_key_code(uint32_t xkb_key, uint32_t sym) {
    switch (sym) {
        case 0xff08u: return 8u;                    // BackSpace
        case 0xff09u: case 0xfe20u: return 9u;      // Tab, ISO_Left_Tab
        case 0xff0du: case 0xff8du: return 13u;     // Return, KP_Enter
        case 0xff1bu: return 27u;                   // Escape
        case 0xffffu: case 0xff9fu: return 127u;    // Delete, KP_Delete
        case 0xff55u: case 0xff9au: return 0x121u;  // Page_Up, KP_Page_Up
        case 0xff56u: case 0xff9bu: return 0x122u;  // Page_Down, KP_Page_Down
        case 0xff57u: case 0xff9cu: return 0x123u;  // End, KP_End
        case 0xff50u: case 0xff95u: return 0x124u;  // Home, KP_Home
        case 0xff51u: case 0xff96u: return 0x125u;  // Left, KP_Left
        case 0xff52u: case 0xff97u: return 0x126u;  // Up, KP_Up
        case 0xff53u: case 0xff98u: return 0x127u;  // Right, KP_Right
        case 0xff54u: case 0xff99u: return 0x128u;  // Down, KP_Down
        default: break;
    }
    uint32_t code = ascii_key(sym);
    if (code) return code;
    // A non-Latin layout: shortcuts follow the Latin letter another layout has on this key.
    if (g_wl.xkb_keymap) {
        uint32_t layouts = xkb_keymap_num_layouts(g_wl.xkb_keymap);
        for (uint32_t l = 0; l < layouts; l++) {
            const uint32_t *syms = NULL;
            if (xkb_keymap_key_get_syms_by_level(g_wl.xkb_keymap, xkb_key, l, 0u, &syms) > 0 && syms) {
                code = ascii_key(syms[0]);
                if (code) return code;
            }
        }
    }
    return 0x1000u + (xkb_key - 8u);
}

// Text comes from printable characters typed without Control, Alt or Super.
static uint32_t text_codepoint(uint32_t cp) {
    if (cp < 0x20u || cp == 0x7fu || (g_wl.mods & (MOD_CTRL | MOD_ALT | MOD_META))) return 0u;
    return cp;
}

static const char *resolve_compose_locale(void) {
    static const char *const vars[3] = { "LC_ALL", "LC_CTYPE", "LANG" };
    for (int i = 0; i < 3; i++) {
        const char *v = getenv(vars[i]);
        if (v && v[0] != '\0') return v;
    }
    return NULL;
}

static void start_compose(void) {
    g_wl.compose_tried = 1;
    struct xkb_compose_table *table = NULL;
    const char *env_loc = resolve_compose_locale();
    if (env_loc) table = xkb_compose_table_new_from_locale(g_wl.xkb_ctx, env_loc, 0u);
    if (!table) table = xkb_compose_table_new_from_locale(g_wl.xkb_ctx, "en_US.UTF-8", 0u);
    if (!table) table = xkb_compose_table_new_from_locale(g_wl.xkb_ctx, "C.UTF-8", 0u);
    if (!table) table = xkb_compose_table_new_from_locale(g_wl.xkb_ctx, "C", 0u);
    if (table) {
        g_wl.compose_st = xkb_compose_state_new(table, 0u);
        xkb_compose_table_unref(table);
    }
}

static void on_kbd_key(void *data, struct wl_proxy *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)data; (void)k;
    g_wl.last_serial = s;
    LinuxWinState *st = g_wl.keyboard_win ? g_wl.keyboard_win
        : (g_wl.window_count == 1u ? g_wl.windows : NULL);
    uint32_t cp = 0;
    uint32_t sym = 0;
    uint32_t xkb_key = key + 8u;
    int allow_repeat = 1;
    if (g_wl.xkb_state) {
        sym = xkb_state_key_get_one_sym(g_wl.xkb_state, xkb_key);
        if (state && !g_wl.compose_tried) start_compose();
        // A modifier key is not part of a sequence: the compose state ignores it (feed
        // returns 0) and keeps the status of the key before, which is not this key's.
        if (state && g_wl.compose_st && xkb_compose_state_feed(g_wl.compose_st, sym) == 1) {
            int cst = xkb_compose_state_get_status(g_wl.compose_st);
            if (cst == XKB_COMPOSE_COMPOSED) {
                uint32_t csym = xkb_compose_state_get_one_sym(g_wl.compose_st);
                cp = xkb_keysym_to_utf32(csym);
                allow_repeat = 0;
            } else if (cst == XKB_COMPOSE_NOTHING) {
                cp = xkb_state_key_get_utf32(g_wl.xkb_state, xkb_key);
            } else {
                // XKB_COMPOSE_COMPOSING or XKB_COMPOSE_CANCELLED: emit no raw text and do not repeat.
                cp = 0u;
                allow_repeat = 0;
            }
        } else {
            cp = xkb_state_key_get_utf32(g_wl.xkb_state, xkb_key);
        }
    }
    if (state) {
        if (allow_repeat && g_wl.repeat_rate > 0 && g_wl.xkb_keymap && xkb_keymap_key_repeats(g_wl.xkb_keymap, xkb_key)) {
            g_wl.repeat_key = key;
            g_wl.repeat_next_ms = now_ms() + (uint64_t)g_wl.repeat_delay_ms;
        } else if (!allow_repeat) {
            g_wl.repeat_key = 0u;
        }
    } else if (key == g_wl.repeat_key) {
        g_wl.repeat_key = 0u;
    }
    if (st) {
        push_event(st, state ? EV_KEY_DOWN : EV_KEY_UP, text_codepoint(cp), core_key_code(xkb_key, sym), g_wl.mods, 0);
        note_time(st, t);
    }
}

// The milliseconds until the held key repeats, or -1 when none does.
static int key_repeat_in_ms(void) {
    if (g_wl.repeat_key == 0u || g_wl.repeat_rate <= 0 || !g_wl.xkb_state || !g_wl.keyboard_win) return -1;
    uint64_t now = now_ms();
    return now >= g_wl.repeat_next_ms ? 0 : (int)(g_wl.repeat_next_ms - now);
}

// Synthesizes the key press of a held key that is due. Only after reading what the compositor
// sent: after a long frame the key's release may be waiting there.
static void pump_key_repeat(void) {
    if (key_repeat_in_ms() != 0) return;
    if (g_wl.compose_st && xkb_compose_state_get_status(g_wl.compose_st) == XKB_COMPOSE_COMPOSING) {
        g_wl.repeat_key = 0u;
        return;
    }
    LinuxWinState *st = g_wl.keyboard_win;
    if (!st) {
        g_wl.repeat_key = 0u;
        return;
    }
    uint64_t now = now_ms();
    uint64_t interval = 1000u / (uint64_t)g_wl.repeat_rate;
    if (interval == 0u) interval = 1u;
    uint32_t xkb_key = g_wl.repeat_key + 8u;
    uint32_t sym = xkb_state_key_get_one_sym(g_wl.xkb_state, xkb_key);
    uint32_t cp = xkb_state_key_get_utf32(g_wl.xkb_state, xkb_key);
    push_event(st, EV_KEY_DOWN, text_codepoint(cp), core_key_code(xkb_key, sym), g_wl.mods, 1);
    note_time(st, (uint32_t)g_wl.repeat_next_ms);
    // A pump that fell behind does not replay the repeats it missed.
    g_wl.repeat_next_ms += interval;
    if (g_wl.repeat_next_ms <= now) g_wl.repeat_next_ms = now + interval;
}

static void on_kbd_mods(void *data, struct wl_proxy *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)data; (void)k; (void)s;
    uint32_t active = dep | lat;
    uint32_t mods = 0u;
    if (g_wl.mod_shift < 32u && (active & (1u << g_wl.mod_shift))) mods |= MOD_SHIFT;
    if (g_wl.mod_ctrl < 32u && (active & (1u << g_wl.mod_ctrl))) mods |= MOD_CTRL;
    if (g_wl.mod_alt < 32u && (active & (1u << g_wl.mod_alt))) mods |= MOD_ALT;
    if (g_wl.mod_meta < 32u && (active & (1u << g_wl.mod_meta))) mods |= MOD_META;
    g_wl.mods = mods;
    if (g_wl.xkb_state) {
        xkb_state_update_mask(g_wl.xkb_state, dep, lat, lock, 0, 0, grp);
    }
}
static void on_kbd_repeat(void *data, struct wl_proxy *k, int32_t rate, int32_t delay) {
    (void)data; (void)k;
    g_wl.repeat_rate = rate;
    g_wl.repeat_delay_ms = delay;
    if (rate <= 0) g_wl.repeat_key = 0u;
}
static void (*keyboard_listener[])(void) = {
    (void (*)(void))on_kbd_keymap,
    (void (*)(void))on_kbd_enter,
    (void (*)(void))on_kbd_leave,
    (void (*)(void))on_kbd_key,
    (void (*)(void))on_kbd_mods,
    (void (*)(void))on_kbd_repeat,
};

// --- Wayland Clipboard (wl_data_device / wl_data_source / wl_data_offer) ---

static int mime_rank(const char *mime) {
    if (!mime) return 0;
    if (strcmp(mime, "text/plain;charset=utf-8") == 0) return 3;
    if (strcmp(mime, "UTF8_STRING") == 0) return 2;
    if (strcmp(mime, "text/plain") == 0) return 1;
    return 0;
}

static const char *offer_mime(int rank) {
    switch (rank) {
        case 3: return "text/plain;charset=utf-8";
        case 2: return "UTF8_STRING";
        case 1: return "text/plain";
        default: return NULL;
    }
}

static DataOffer *find_offer(struct wl_proxy *proxy) {
    if (!proxy) return NULL;
    for (DataOffer *o = g_wl.offers; o; o = o->next) {
        if (o->proxy == proxy) return o;
    }
    return NULL;
}

static void destroy_offer(DataOffer *offer) {
    if (!offer) return;
    DataOffer **pp = &g_wl.offers;
    while (*pp) {
        if (*pp == offer) {
            *pp = offer->next;
            break;
        }
        pp = &(*pp)->next;
    }
    if (g_wl.selection_offer == offer) g_wl.selection_offer = NULL;
    if (g_wl.dnd_offer == offer) g_wl.dnd_offer = NULL;
    // wl_data_offer.destroy (opcode 2)
    destroy_proxy_req(offer->proxy, 2u, 1u);
    free(offer);
}

static void on_data_offer_offer(void *data, struct wl_proxy *proxy, const char *mime) {
    (void)proxy;
    DataOffer *offer = (DataOffer *)data;
    if (!offer) return;
    int r = mime_rank(mime);
    if (r > offer->best_rank) offer->best_rank = r;
}
static void on_data_offer_src_actions(void *data, struct wl_proxy *offer, uint32_t actions) { (void)data; (void)offer; (void)actions; }
static void on_data_offer_action(void *data, struct wl_proxy *offer, uint32_t action) { (void)data; (void)offer; (void)action; }
static void (*data_offer_listener[])(void) = {
    (void (*)(void))on_data_offer_offer,
    (void (*)(void))on_data_offer_src_actions,
    (void (*)(void))on_data_offer_action,
};

static void on_data_dev_offer(void *data, struct wl_proxy *dev, struct wl_proxy *proxy) {
    (void)data; (void)dev;
    if (!proxy) return;
    DataOffer *offer = (DataOffer *)calloc(1, sizeof(DataOffer));
    if (!offer) {
        destroy_proxy_req(proxy, 2u, 1u);
        return;
    }
    offer->proxy = proxy;
    offer->next = g_wl.offers;
    g_wl.offers = offer;
    wl_proxy_add_listener(proxy, data_offer_listener, offer);
}
static void on_data_dev_enter(void *data, struct wl_proxy *d, uint32_t serial, struct wl_proxy *sf, int32_t x, int32_t y, struct wl_proxy *proxy) {
    (void)data; (void)d; (void)sf; (void)x; (void)y;
    DataOffer *next_dnd = find_offer(proxy);
    if (g_wl.dnd_offer && g_wl.dnd_offer != next_dnd) {
        DataOffer *prev = g_wl.dnd_offer;
        prev->is_dnd = 0;
        g_wl.dnd_offer = NULL;
        if (!prev->is_selection) destroy_offer(prev);
    }
    g_wl.dnd_offer = next_dnd;
    if (next_dnd) {
        next_dnd->is_dnd = 1;
        // wl_data_offer.accept (opcode 0) with NULL mime declines DnD cleanly.
        wl_proxy_marshal_flags(next_dnd->proxy, 0u, NULL, wl_proxy_get_version(next_dnd->proxy), 0u, serial, NULL);
    }
}
static void on_data_dev_leave(void *data, struct wl_proxy *d) {
    (void)data; (void)d;
    if (g_wl.dnd_offer) {
        DataOffer *prev = g_wl.dnd_offer;
        prev->is_dnd = 0;
        g_wl.dnd_offer = NULL;
        if (!prev->is_selection) destroy_offer(prev);
    }
}
static void on_data_dev_motion(void *data, struct wl_proxy *d, uint32_t t, int32_t x, int32_t y) { (void)data; (void)d; (void)t; (void)x; (void)y; }
static void on_data_dev_drop(void *data, struct wl_proxy *d) {
    (void)data; (void)d;
    if (g_wl.dnd_offer) {
        DataOffer *prev = g_wl.dnd_offer;
        prev->is_dnd = 0;
        g_wl.dnd_offer = NULL;
        if (!prev->is_selection) destroy_offer(prev);
    }
}
static void on_data_dev_selection(void *data, struct wl_proxy *dev, struct wl_proxy *proxy) {
    (void)data; (void)dev;
    DataOffer *next_sel = find_offer(proxy);
    if (g_wl.selection_offer && g_wl.selection_offer != next_sel) {
        DataOffer *prev = g_wl.selection_offer;
        prev->is_selection = 0;
        g_wl.selection_offer = NULL;
        if (!prev->is_dnd) destroy_offer(prev);
    }
    g_wl.selection_offer = next_sel;
    if (next_sel) {
        next_sel->is_selection = 1;
        if (!g_wl.data_src) g_wl.clip_self_owned = 0;
    } else if (!g_wl.data_src) {
        g_wl.clip_self_owned = 0;
    }
}
static void (*data_device_listener[])(void) = {
    (void (*)(void))on_data_dev_offer,
    (void (*)(void))on_data_dev_enter,
    (void (*)(void))on_data_dev_leave,
    (void (*)(void))on_data_dev_motion,
    (void (*)(void))on_data_dev_drop,
    (void (*)(void))on_data_dev_selection,
};

static int step_clip_send(ClipSend *s) {
    while (s->offset < s->blob->len) {
        uint64_t rem = s->blob->len - s->offset;
        size_t chunk = rem > 65536u ? 65536u : (size_t)rem;
        ssize_t w = write_nosigpipe(s->fd, s->blob->data + s->offset, chunk);
        if (w > 0) {
            s->offset += (uint64_t)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0; // wait for POLLOUT
        } else {
            return 1; // error (EPIPE, etc.) — done
        }
    }
    return 1; // complete
}

static void finish_clip_send(ClipSend **pp) {
    ClipSend *s = *pp;
    *pp = s->next;
    if (s->fd >= 0) close(s->fd);
    clip_blob_unref(s->blob);
    free(s);
}

static void pump_clip_sends(void) {
    ClipSend **pp = &g_wl.sends;
    while (*pp) {
        if (step_clip_send(*pp)) {
            finish_clip_send(pp);
        } else {
            pp = &(*pp)->next;
        }
    }
}

static int step_clip_recv(ClipRecv *r) {
    uint8_t tmp[16384];
    for (;;) {
        ssize_t got = fd_read_bytes(r->fd, tmp, sizeof(tmp));
        if (got > 0) {
            uint64_t add = (uint64_t)got;
            if (r->len + add > r->limit) {
                fprintf(stderr, "ui_host_linux: clipboard paste refused: payload exceeds %llu-byte limit\n",
                        (unsigned long long)r->limit);
                free(r->buf);
                r->buf = NULL;
                push_event(r->win, EV_CLIPBOARD_PASTE, CLIP_PASTE_TOO_LARGE, (uint32_t)r->limit, 0u, 0u);
                return 1;
            }
            if (r->len + add > r->cap) {
                uint64_t next_cap = r->cap ? r->cap * 2u : 4096u;
                while (next_cap < r->len + add) next_cap *= 2u;
                if (next_cap > r->limit) next_cap = r->limit;
                uint8_t *nb = (uint8_t *)realloc(r->buf, (size_t)next_cap);
                if (!nb) {
                    free(r->buf);
                    r->buf = NULL;
                    push_event(r->win, EV_CLIPBOARD_PASTE, CLIP_PASTE_FAILED, 0u, 0u, 0u);
                    return 1;
                }
                r->buf = nb;
                r->cap = next_cap;
            }
            memcpy(r->buf + r->len, tmp, (size_t)add);
            r->len += add;
        } else if (got == 0) {
            if (r->len == 0u) {
                free(r->buf);
                r->buf = NULL;
                push_event(r->win, EV_CLIPBOARD_PASTE, CLIP_PASTE_EMPTY, 0u, 0u, 0u);
            } else {
                push_event_owned_payload(r->win, EV_CLIPBOARD_PASTE, CLIP_PASTE_OK, 0u, 0u, 0u, r->buf, (uint32_t)r->len);
                r->buf = NULL;
            }
            return 1;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            free(r->buf);
            r->buf = NULL;
            push_event(r->win, EV_CLIPBOARD_PASTE, CLIP_PASTE_FAILED, 0u, 0u, 0u);
            return 1;
        }
    }
}

static void finish_clip_recv(ClipRecv **pp) {
    ClipRecv *r = *pp;
    *pp = r->next;
    if (r->fd >= 0) close(r->fd);
    free(r->buf);
    free(r);
}

static void pump_clip_recvs(void) {
    ClipRecv **pp = &g_wl.recvs;
    while (*pp) {
        if (step_clip_recv(*pp)) {
            finish_clip_recv(pp);
        } else {
            pp = &(*pp)->next;
        }
    }
}

static void on_data_src_target(void *data, struct wl_proxy *src, const char *mime) { (void)data; (void)src; (void)mime; }
static void on_data_src_send(void *data, struct wl_proxy *src, const char *mime, int fd) {
    (void)data; (void)src;
    if (fd < 0) return;
    if (mime_rank(mime) == 0 || !g_wl.clip_blob || g_wl.clip_blob->len == 0u) {
        close(fd);
        return;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return;
    }
    ClipSend *s = (ClipSend *)calloc(1, sizeof(ClipSend));
    if (!s) {
        close(fd);
        return;
    }
    s->fd = fd;
    s->blob = clip_blob_ref(g_wl.clip_blob);
    s->offset = 0u;
    if (step_clip_send(s)) {
        close(s->fd);
        clip_blob_unref(s->blob);
        free(s);
        return;
    }
    s->next = g_wl.sends;
    g_wl.sends = s;
}
static void on_data_src_cancelled(void *data, struct wl_proxy *src) {
    (void)data;
    if (g_wl.data_src == src) {
        destroy_proxy_req(src, 1u, 1u);
        g_wl.data_src = NULL;
        g_wl.clip_self_owned = 0;
    }
}
static void on_data_src_dnd_drop(void *data, struct wl_proxy *s) { (void)data; (void)s; }
static void on_data_src_dnd_fin(void *data, struct wl_proxy *s) { (void)data; (void)s; }
static void on_data_src_action(void *data, struct wl_proxy *s, uint32_t a) { (void)data; (void)s; (void)a; }
static void (*data_source_listener[])(void) = {
    (void (*)(void))on_data_src_target,
    (void (*)(void))on_data_src_send,
    (void (*)(void))on_data_src_cancelled,
    (void (*)(void))on_data_src_dnd_drop,
    (void (*)(void))on_data_src_dnd_fin,
    (void (*)(void))on_data_src_action,
};

// --- Wayland IME (zwp_text_input_v3) ---

static void ime_set_buf(char **buf, uint32_t *len, const char *text) {
    free(*buf);
    *buf = NULL;
    *len = 0u;
    if (!text) return;
    size_t n = strlen(text);
    if (n == 0u) return;
    if (n > CLIPBOARD_LIMIT) n = CLIPBOARD_LIMIT;
    char *copy = (char *)malloc(n + 1u);
    if (!copy) return;
    memcpy(copy, text, n);
    copy[n] = '\0';
    *buf = copy;
    *len = (uint32_t)n;
}

static void ime_reset_pending(void) {
    free(g_wl.ime_pending_preedit);
    g_wl.ime_pending_preedit = NULL;
    g_wl.ime_pending_preedit_len = 0u;
    g_wl.ime_preedit_c0 = 0;
    g_wl.ime_preedit_c1 = 0;
    g_wl.ime_has_preedit = 0;
    free(g_wl.ime_pending_commit);
    g_wl.ime_pending_commit = NULL;
    g_wl.ime_pending_commit_len = 0u;
    g_wl.ime_has_commit = 0;
    g_wl.ime_delete_before = 0u;
    g_wl.ime_delete_after = 0u;
    g_wl.ime_has_delete = 0;
}

static void on_ti_enter(void *data, struct wl_proxy *ti, struct wl_proxy *surf) {
    (void)data; (void)ti;
    g_wl.ime_win = find_window_by_surface(surf);
    ime_reset_pending();
}
static void on_ti_leave(void *data, struct wl_proxy *ti, struct wl_proxy *surf) {
    (void)data; (void)ti;
    LinuxWinState *w = find_window_by_surface(surf);
    if (!w) w = g_wl.ime_win;
    if (w && g_wl.ime_preedit_active) {
        push_event(w, EV_IME_PREEDIT, 0u, 0u, 0u, 0u);
        g_wl.ime_preedit_active = 0;
    }
    ime_reset_pending();
    if (g_wl.ime_win == w) g_wl.ime_win = NULL;
}
static void on_ti_preedit(void *data, struct wl_proxy *ti, const char *text, int32_t c0, int32_t c1) {
    (void)data; (void)ti;
    g_wl.ime_has_preedit = 1;
    ime_set_buf(&g_wl.ime_pending_preedit, &g_wl.ime_pending_preedit_len, text);
    int32_t lim = (int32_t)g_wl.ime_pending_preedit_len;
    if (c0 < 0) c0 = 0;
    if (c1 < 0) c1 = 0;
    if (c0 > lim) c0 = lim;
    if (c1 > lim) c1 = lim;
    if (c1 < c0) c1 = c0;
    g_wl.ime_preedit_c0 = c0;
    g_wl.ime_preedit_c1 = c1;
}
static void on_ti_commit(void *data, struct wl_proxy *ti, const char *text) {
    (void)data; (void)ti;
    if (text && *text) {
        g_wl.ime_has_commit = 1;
        ime_set_buf(&g_wl.ime_pending_commit, &g_wl.ime_pending_commit_len, text);
    } else {
        g_wl.ime_has_commit = 0;
        ime_set_buf(&g_wl.ime_pending_commit, &g_wl.ime_pending_commit_len, NULL);
    }
}
static void on_ti_delete_surrounding(void *data, struct wl_proxy *ti, uint32_t before, uint32_t after) {
    (void)data; (void)ti;
    g_wl.ime_has_delete = (before > 0u || after > 0u);
    g_wl.ime_delete_before = before;
    g_wl.ime_delete_after = after;
}
static void on_ti_done(void *data, struct wl_proxy *ti, uint32_t serial) {
    (void)data; (void)ti; (void)serial;
    LinuxWinState *w = g_wl.ime_win ? g_wl.ime_win
        : (g_wl.keyboard_win ? g_wl.keyboard_win
        : (g_wl.window_count == 1u ? g_wl.windows : NULL));
    if (w) {
        int had_preedit = g_wl.ime_preedit_active;
        // zwp_text_input_v3.done order:
        // 1. Replace existing preedit with cursor (when deleting surrounding text).
        // 2. Delete requested surrounding text.
        // 3. Insert commit string.
        // 4. Insert new preedit text (or clear existing preedit when omitted).
        if (g_wl.ime_has_delete) {
            if (had_preedit) {
                push_event(w, EV_IME_PREEDIT, 0u, 0u, 0u, 0u);
                had_preedit = 0;
                g_wl.ime_preedit_active = 0;
            }
            push_event(w, EV_IME_DELETE, g_wl.ime_delete_before, g_wl.ime_delete_after, 0u, 0u);
        }
        if (g_wl.ime_has_commit && g_wl.ime_pending_commit_len > 0u) {
            push_event_payload(w, EV_IME_COMMIT, 0u, 0u, 0u, 0u,
                               (const uint8_t *)g_wl.ime_pending_commit, g_wl.ime_pending_commit_len);
            had_preedit = 0;
            g_wl.ime_preedit_active = 0;
        }
        if (g_wl.ime_has_preedit && g_wl.ime_pending_preedit_len > 0u) {
            push_event_payload(w, EV_IME_PREEDIT, 0u,
                               (uint32_t)g_wl.ime_preedit_c0, (uint32_t)g_wl.ime_preedit_c1, 0u,
                               (const uint8_t *)g_wl.ime_pending_preedit, g_wl.ime_pending_preedit_len);
            g_wl.ime_preedit_active = 1;
        } else if (had_preedit) {
            push_event(w, EV_IME_PREEDIT, 0u, 0u, 0u, 0u);
            g_wl.ime_preedit_active = 0;
        }
    }
    ime_reset_pending();
}
static void (*text_input_listener[])(void) = {
    (void (*)(void))on_ti_enter,
    (void (*)(void))on_ti_leave,
    (void (*)(void))on_ti_preedit,
    (void (*)(void))on_ti_commit,
    (void (*)(void))on_ti_delete_surrounding,
    (void (*)(void))on_ti_done,
};

static void on_seat_caps(void *data, struct wl_proxy *seat, uint32_t caps) {
    (void)data;
    if ((caps & 1u) && !g_wl.pointer) {
        g_wl.pointer = wl_proxy_marshal_flags(seat, 0u, &wl_pointer_interface, wl_proxy_get_version(seat), 0u, NULL);
        if (g_wl.pointer) {
            wl_proxy_add_listener(g_wl.pointer, pointer_listener, &g_wl);
            if (g_wl.cursor_mgr && !g_wl.cursor_dev) {
                g_wl.cursor_dev = wl_proxy_marshal_flags(
                    g_wl.cursor_mgr, 1u, &wp_cursor_shape_device_v1_iface, 1u, 0u, NULL, g_wl.pointer);
            }
        }
    } else if (!(caps & 1u) && g_wl.pointer) {
        destroy_proxy_req(g_wl.cursor_dev, 0u, 1u);
        g_wl.cursor_dev = NULL;
        destroy_proxy_req(g_wl.pointer, 1u, 3u);
        g_wl.pointer = NULL;
        g_wl.pointer_win = NULL;
    }
    if ((caps & 2u) && !g_wl.keyboard) {
        g_wl.keyboard = wl_proxy_marshal_flags(seat, 1u, &wl_keyboard_interface, wl_proxy_get_version(seat), 0u, NULL);
        if (g_wl.keyboard) wl_proxy_add_listener(g_wl.keyboard, keyboard_listener, &g_wl);
    } else if (!(caps & 2u) && g_wl.keyboard) {
        destroy_proxy_req(g_wl.keyboard, 0u, 3u);
        g_wl.keyboard = NULL;
        g_wl.keyboard_win = NULL;
        g_wl.repeat_key = 0u;
        if (g_wl.compose_st) xkb_compose_state_reset(g_wl.compose_st);
    }
}
static void on_seat_name(void *data, struct wl_proxy *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}
static void (*seat_listener[])(void) = {
    (void (*)(void))on_seat_caps,
    (void (*)(void))on_seat_name,
};

static void on_presentation_clock(void *data, struct wl_proxy *p, uint32_t clock) {
    (void)data; (void)p;
    g_wl.presentation_clock = clock;
}
static void (*presentation_listener[])(void) = { (void (*)(void))on_presentation_clock };

// Keeps what became of the frame for hlinw_presented. `display_us` is 0 when nobody can say when
// it was on screen, or it never was.
static void feedback_done(Feedback *asked, uint64_t display_us, uint32_t refresh_ns) {
    LinuxWinState *st = asked->win;
    wl_proxy_destroy(asked->proxy);
    asked->proxy = NULL;
    if (st->shown_count == MAX_FEEDBACK) {
        st->shown_count -= 1u;
        memmove(st->shown, st->shown + SHOWN_WORDS, st->shown_count * SHOWN_WORDS * sizeof(uint64_t));
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t *out = &st->shown[st->shown_count * SHOWN_WORDS];
    out[0] = asked->frame;
    out[1] = display_us;
    out[2] = (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
    out[3] = st->period_us;
    out[4] = refresh_ns / 1000u;
    st->shown_count += 1u;
}
static void on_feedback_output(void *data, struct wl_proxy *f, struct wl_proxy *output) { (void)data; (void)f; (void)output; }
static void on_feedback_presented(
    void *data, struct wl_proxy *f,
    uint32_t sec_hi, uint32_t sec_lo, uint32_t nsec, uint32_t refresh, uint32_t seq_hi, uint32_t seq_lo, uint32_t flags)
{
    (void)f;
    Feedback *asked = (Feedback *)data;
    LinuxWinState *st = asked->win;
    uint64_t ns = (((uint64_t)sec_hi << 32) | sec_lo) * 1000000000u + nsec;
    uint64_t seq = ((uint64_t)seq_hi << 32) | seq_lo;
    // A compositor that shows its picture in a window, or to nobody, says when it drew. That is
    // not when the frame was seen.
    int timed = g_wl.presentation_clock == (uint32_t)CLOCK_MONOTONIC && (flags & WP_FEEDBACK_HW_COMPLETION);
    if (!timed) {
        st->vblank_seq = st->period_us = 0u;
    } else {
        st->period_us = st->vblank_seq && seq > st->vblank_seq && ns > st->vblank_ns
            ? (ns - st->vblank_ns) / (seq - st->vblank_seq) / 1000u : 0u;
        st->vblank_seq = seq;
        st->vblank_ns = ns;
    }
    feedback_done(asked, timed ? ns / 1000u : 0u, refresh);
}
static void on_feedback_discarded(void *data, struct wl_proxy *f) {
    (void)f;
    feedback_done((Feedback *)data, 0u, 0u);
}
static void (*feedback_listener[])(void) = {
    (void (*)(void))on_feedback_output,
    (void (*)(void))on_feedback_presented,
    (void (*)(void))on_feedback_discarded,
};

static void on_registry_global(void *data, struct wl_proxy *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)data;
    if (strcmp(iface, "wl_compositor") == 0 && !g_wl.compositor) {
        uint32_t v = ver < 6u ? ver : 6u;
        g_wl.compositor = wl_proxy_marshal_flags(reg, 0u, &wl_compositor_interface, v, 0u, name, "wl_compositor", v, NULL);
    } else if (strcmp(iface, "wl_subcompositor") == 0 && !g_wl.subcompositor) {
        g_wl.subcompositor = wl_proxy_marshal_flags(reg, 0u, &wl_subcompositor_interface, 1u, 0u, name, "wl_subcompositor", 1u, NULL);
    } else if (strcmp(iface, "wl_seat") == 0 && !g_wl.seat) {
        uint32_t v = ver < 8u ? ver : 8u; // 8: wl_pointer.axis_value120
        g_wl.seat = wl_proxy_marshal_flags(reg, 0u, &wl_seat_interface, v, 0u, name, "wl_seat", v, NULL);
        if (g_wl.seat) wl_proxy_add_listener(g_wl.seat, seat_listener, &g_wl);
    } else if (strcmp(iface, "xdg_wm_base") == 0 && !g_wl.xdg_wm_base) {
        uint32_t v = ver < 6u ? ver : 6u;
        g_wl.xdg_wm_base = wl_proxy_marshal_flags(reg, 0u, &xdg_wm_base_iface, v, 0u, name, "xdg_wm_base", v, NULL);
        if (g_wl.xdg_wm_base) wl_proxy_add_listener(g_wl.xdg_wm_base, wm_base_listener, &g_wl);
    } else if (strcmp(iface, "wp_fractional_scale_manager_v1") == 0 && !g_wl.frac_mgr) {
        g_wl.frac_mgr = wl_proxy_marshal_flags(reg, 0u, &wp_fractional_scale_manager_v1_iface, 1u, 0u, name, "wp_fractional_scale_manager_v1", 1u, NULL);
    } else if (strcmp(iface, "wp_viewporter") == 0 && !g_wl.viewporter) {
        g_wl.viewporter = wl_proxy_marshal_flags(reg, 0u, &wp_viewporter_iface, 1u, 0u, name, "wp_viewporter", 1u, NULL);
    } else if (strcmp(iface, "wp_cursor_shape_manager_v1") == 0 && !g_wl.cursor_mgr) {
        g_wl.cursor_mgr = wl_proxy_marshal_flags(reg, 0u, &wp_cursor_shape_manager_v1_iface, 1u, 0u, name, "wp_cursor_shape_manager_v1", 1u, NULL);
    } else if (strcmp(iface, "wl_data_device_manager") == 0 && !g_wl.data_mgr) {
        uint32_t v = ver < 3u ? ver : 3u;
        g_wl.data_mgr = wl_proxy_marshal_flags(reg, 0u, &wl_data_device_manager_interface, v, 0u, name, "wl_data_device_manager", v, NULL);
    } else if (strcmp(iface, "zxdg_decoration_manager_v1") == 0 && !g_wl.deco_mgr) {
        g_wl.deco_mgr = wl_proxy_marshal_flags(reg, 0u, &zxdg_decoration_manager_v1_iface, 1u, 0u, name, "zxdg_decoration_manager_v1", 1u, NULL);
    } else if (strcmp(iface, "xdg_activation_v1") == 0 && !g_wl.activation) {
        g_wl.activation = wl_proxy_marshal_flags(reg, 0u, &xdg_activation_v1_iface, 1u, 0u, name, "xdg_activation_v1", 1u, NULL);
    } else if (strcmp(iface, "wp_presentation") == 0 && !g_wl.presentation) {
        g_wl.presentation = wl_proxy_marshal_flags(reg, 0u, &wp_presentation_iface, 1u, 0u, name, "wp_presentation", 1u, NULL);
        if (g_wl.presentation) wl_proxy_add_listener(g_wl.presentation, presentation_listener, &g_wl);
    } else if (strcmp(iface, "zwp_text_input_manager_v3") == 0 && !g_wl.ti_mgr) {
        g_wl.ti_mgr = wl_proxy_marshal_flags(reg, 0u, &zwp_text_input_manager_v3_iface, 1u, 0u, name, "zwp_text_input_manager_v3", 1u, NULL);
    }
}
static void on_registry_remove(void *data, struct wl_proxy *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}
static void (*registry_listener[])(void) = {
    (void (*)(void))on_registry_global,
    (void (*)(void))on_registry_remove,
};

// Ends the wait in hlinw_poll_events, which paces an app that is drawing. It is not an event: one
// that asked for a redraw would have every window drawing for ever.
static void on_frame_done(void *data, struct wl_proxy *cb, uint32_t time_ms) {
    LinuxWinState *st = (LinuxWinState *)data;
    (void)time_ms;
    if (st->frame_cb == cb) {
        wl_proxy_destroy(cb);
        st->frame_cb = NULL;
    }
}
static void (*frame_listener[])(void) = { (void (*)(void))on_frame_done };

static void arm_frame_callback(LinuxWinState *st) {
    if (st->surface && !st->frame_cb) {
        st->frame_cb = wl_proxy_marshal_flags(st->surface, 3u, &wl_callback_interface, 1u, 0u, NULL);
        if (st->frame_cb) wl_proxy_add_listener(st->frame_cb, frame_listener, st);
    }
}

static void conn_teardown(void) {
    while (g_wl.sends) finish_clip_send(&g_wl.sends);
    while (g_wl.recvs) finish_clip_recv(&g_wl.recvs);
    while (g_wl.offers) destroy_offer(g_wl.offers);
    g_wl.selection_offer = NULL;
    g_wl.dnd_offer = NULL;
    clip_blob_unref(g_wl.clip_blob);
    g_wl.clip_blob = NULL;
    ime_reset_pending();

    destroy_proxy_req(g_wl.data_src, 1u, 1u);
    destroy_proxy_req(g_wl.data_dev, 2u, 2u);
    if (g_wl.data_mgr) wl_proxy_destroy(g_wl.data_mgr);
    destroy_proxy_req(g_wl.text_input, 0u, 1u);
    destroy_proxy_req(g_wl.ti_mgr, 0u, 1u);
    destroy_proxy_req(g_wl.cursor_dev, 0u, 1u);
    destroy_proxy_req(g_wl.cursor_mgr, 0u, 1u);
    destroy_proxy_req(g_wl.activation, 0u, 1u);
    destroy_proxy_req(g_wl.presentation, 0u, 1u);
    destroy_proxy_req(g_wl.deco_mgr, 0u, 1u);
    destroy_proxy_req(g_wl.frac_mgr, 0u, 1u);
    destroy_proxy_req(g_wl.viewporter, 0u, 1u);
    destroy_proxy_req(g_wl.keyboard, 0u, 3u);
    destroy_proxy_req(g_wl.pointer, 1u, 3u);
    destroy_proxy_req(g_wl.seat, 3u, 5u);
    destroy_proxy_req(g_wl.xdg_wm_base, 0u, 1u);
    if (g_wl.subcompositor) wl_proxy_destroy(g_wl.subcompositor);
    if (g_wl.compositor) wl_proxy_destroy(g_wl.compositor);
    if (g_wl.registry) wl_proxy_destroy(g_wl.registry);
    if (g_wl.display) {
        if (!wl_display_get_error(g_wl.display)) {
            wl_display_roundtrip(g_wl.display);
        }
        wl_display_disconnect(g_wl.display);
    }
    if (g_wl.compose_st) xkb_compose_state_unref(g_wl.compose_st);
    if (g_wl.xkb_state) xkb_state_unref(g_wl.xkb_state);
    if (g_wl.xkb_keymap) xkb_keymap_unref(g_wl.xkb_keymap);
    if (g_wl.xkb_ctx) xkb_context_unref(g_wl.xkb_ctx);
    memset(&g_wl, 0, sizeof(g_wl));
}

static int conn_acquire(void) {
    if (g_wl.display) return 0;
    bind_wayland_types();
    g_wl.mod_shift = g_wl.mod_ctrl = g_wl.mod_alt = g_wl.mod_meta = XKB_MOD_INVALID;
    // wl_keyboard.repeat_info replaces these on seats that send it (version 4 and later).
    g_wl.repeat_rate = 25;
    g_wl.repeat_delay_ms = 600;
    g_wl.display = wl_display_connect(NULL);
    if (!g_wl.display) {
        memset(&g_wl, 0, sizeof(g_wl));
        const char *ws = getenv("WAYLAND_SOCKET");
        const char *wd = getenv("WAYLAND_DISPLAY");
        const char *xr = getenv("XDG_RUNTIME_DIR");
        if ((!ws || !ws[0]) && (!wd || !wd[0])) return WIN_OPEN_ERR_NO_WAYLAND_DISPLAY;
        if ((!ws || !ws[0]) && wd && wd[0] != '/' && (!xr || !xr[0])) return WIN_OPEN_ERR_NO_RUNTIME_DIR;
        return WIN_OPEN_ERR_CONNECT_FAILED;
    }

    g_wl.registry = wl_proxy_marshal_flags(
        (struct wl_proxy *)g_wl.display, 1u, &wl_registry_interface, 1u, 0u, NULL);
    wl_proxy_add_listener(g_wl.registry, registry_listener, &g_wl);
    wl_display_roundtrip(g_wl.display);
    wl_display_roundtrip(g_wl.display);

    if (!g_wl.compositor) {
        conn_teardown();
        return WIN_OPEN_ERR_MISSING_COMPOSITOR;
    }
    if (!g_wl.xdg_wm_base) {
        conn_teardown();
        return WIN_OPEN_ERR_MISSING_XDG_WM_BASE;
    }
    if (g_wl.cursor_mgr && g_wl.pointer && !g_wl.cursor_dev) {
        g_wl.cursor_dev = wl_proxy_marshal_flags(
            g_wl.cursor_mgr, 1u, &wp_cursor_shape_device_v1_iface, 1u, 0u, NULL, g_wl.pointer);
    }
    if (g_wl.data_mgr && g_wl.seat && !g_wl.data_dev) {
        // wl_data_device_manager.get_data_device (opcode 1)
        g_wl.data_dev = wl_proxy_marshal_flags(
            g_wl.data_mgr, 1u, &wl_data_device_interface, wl_proxy_get_version(g_wl.data_mgr), 0u, NULL, g_wl.seat);
        if (g_wl.data_dev) wl_proxy_add_listener(g_wl.data_dev, data_device_listener, &g_wl);
    }
    if (g_wl.ti_mgr && g_wl.seat && !g_wl.text_input) {
        // zwp_text_input_manager_v3.get_text_input (opcode 1)
        g_wl.text_input = wl_proxy_marshal_flags(
            g_wl.ti_mgr, 1u, &zwp_text_input_v3_iface, 1u, 0u, NULL, g_wl.seat);
        if (g_wl.text_input) wl_proxy_add_listener(g_wl.text_input, text_input_listener, &g_wl);
    }
    return 0;
}

// ============================================================================
// Exported FFI functions (`hlinw_` prefix)
// ============================================================================

void *hlinw_open(
    const uint8_t *title_ptr, uint64_t title_len,
    uint32_t width, uint32_t height,
    uint64_t *out_meta_ptr, uint64_t out_meta_len)
{
    if (out_meta_ptr && out_meta_len >= 1u) out_meta_ptr[0] = 0u;
    LinuxWinState *st = (LinuxWinState *)calloc(1, sizeof(LinuxWinState));
    if (!st) {
        if (out_meta_ptr && out_meta_len >= 1u) out_meta_ptr[0] = WIN_OPEN_ERR_OOM;
        return NULL;
    }
    st->width = width ? width : 800u;
    st->height = height ? height : 600u;
    st->scale_x120 = 120u;
    st->axis_source = AXIS_SOURCE_NONE;
    st->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    for (uint32_t i = 0u; i < EXTRA_FDS; i++) st->extra_fds[i] = -1;
    if (st->wake_fd < 0) {
        if (out_meta_ptr && out_meta_len >= 1u) out_meta_ptr[0] = WIN_OPEN_ERR_WAKE_FD_FAILED;
        free(st);
        return NULL;
    }

    int conn_err = conn_acquire();
    if (conn_err != 0) {
        if (out_meta_ptr && out_meta_len >= 1u) out_meta_ptr[0] = (uint64_t)conn_err;
        close(st->wake_fd);
        free(st);
        return NULL;
    }

    st->surface = wl_proxy_marshal_flags(
        g_wl.compositor, 0u, &wl_surface_interface, wl_proxy_get_version(g_wl.compositor), 0u, NULL);
    st->xdg_surface = st->surface ? wl_proxy_marshal_flags(
        g_wl.xdg_wm_base, 2u, &xdg_surface_iface, wl_proxy_get_version(g_wl.xdg_wm_base), 0u, NULL, st->surface) : NULL;
    if (st->xdg_surface) wl_proxy_add_listener(st->xdg_surface, xdg_surface_listener, st);

    st->xdg_toplevel = st->xdg_surface ? wl_proxy_marshal_flags(
        st->xdg_surface, 1u, &xdg_toplevel_iface, wl_proxy_get_version(st->xdg_surface), 0u, NULL) : NULL;
    if (st->xdg_toplevel) wl_proxy_add_listener(st->xdg_toplevel, xdg_toplevel_listener, st);

    if (!st->surface || !st->xdg_surface || !st->xdg_toplevel) {
        if (out_meta_ptr && out_meta_len >= 1u) out_meta_ptr[0] = WIN_OPEN_ERR_SURFACE_FAILED;
        st->next = g_wl.windows;
        g_wl.windows = st;
        g_wl.window_count += 1u;
        hlinw_close(st);
        return NULL;
    }

    if (g_wl.deco_mgr) {
        // zxdg_decoration_manager_v1.get_toplevel_decoration (opcode 1)
        st->deco = wl_proxy_marshal_flags(
            g_wl.deco_mgr, 1u, &zxdg_toplevel_decoration_v1_iface, 1u, 0u, NULL, st->xdg_toplevel);
        if (st->deco) {
            wl_proxy_add_listener(st->deco, deco_listener, st);
            request_decoration_mode(st);
        }
    }

    // Without a viewport a scaled buffer would make the window larger, so the scale stays 1.
    if (g_wl.frac_mgr && g_wl.viewporter) {
        // wp_viewporter.get_viewport (opcode 1)
        st->viewport = wl_proxy_marshal_flags(
            g_wl.viewporter, 1u, &wp_viewport_iface, 1u, 0u, NULL, st->surface);
        fit_viewport(st);
        st->frac_scale = wl_proxy_marshal_flags(
            g_wl.frac_mgr, 1u, &wp_fractional_scale_v1_iface, 1u, 0u, NULL, st->surface);
        if (st->frac_scale) wl_proxy_add_listener(st->frac_scale, frac_scale_listener, st);
    }

    st->next = g_wl.windows;
    g_wl.windows = st;
    g_wl.window_count += 1u;

    hlinw_set_title(st, title_ptr, title_len);
    arm_frame_callback(st);
    // wl_surface.commit (opcode 6)
    wl_proxy_marshal_flags(st->surface, 6u, NULL, wl_proxy_get_version(st->surface), 0u);
    wl_display_roundtrip(g_wl.display);

    if (out_meta_ptr && out_meta_len >= 5u) {
        out_meta_ptr[0] = (uint64_t)(uintptr_t)g_wl.display;
        out_meta_ptr[1] = (uint64_t)(uintptr_t)st->surface;
        out_meta_ptr[2] = (uint64_t)(uint32_t)st->wake_fd;
        out_meta_ptr[3] = (uint64_t)st->scale_x120;
        out_meta_ptr[4] = g_wl.presentation ? 1u : 0u;
    }
    return st;
}

void hlinw_close(void *win) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st) return;

    LinuxWinState **wp = &g_wl.windows;
    while (*wp) {
        if (*wp == st) {
            *wp = st->next;
            if (g_wl.window_count > 0u) g_wl.window_count -= 1u;
            break;
        }
        wp = &(*wp)->next;
    }
    if (g_wl.pointer_win == st) g_wl.pointer_win = NULL;
    if (g_wl.keyboard_win == st) {
        g_wl.keyboard_win = NULL;
        g_wl.repeat_key = 0u;
        if (g_wl.compose_st) xkb_compose_state_reset(g_wl.compose_st);
    }
    if (g_wl.ime_win == st) {
        g_wl.ime_win = NULL;
        g_wl.ime_preedit_active = 0;
        ime_reset_pending();
    }

    ClipRecv **rp = &g_wl.recvs;
    while (*rp) {
        if ((*rp)->win == st) {
            finish_clip_recv(rp);
        } else {
            rp = &(*rp)->next;
        }
    }

    clear_delivered_payloads(st);
    for (uint32_t i = 0u; i < RING_CAP; i++) {
        free(st->ring_payload[i]);
        st->ring_payload[i] = NULL;
        st->ring_payload_len[i] = 0u;
    }

    for (uint32_t i = 0; i < st->sublayer_count; i++) {
        destroy_proxy_req(st->sublayers[i].subsurface, 0u, 1u);
        destroy_proxy_req(st->sublayers[i].surface, 0u, 1u);
    }
    for (uint32_t i = 0; i < MAX_FEEDBACK; i++) {
        if (st->feedback[i].proxy) wl_proxy_destroy(st->feedback[i].proxy);
    }
    if (st->frame_cb) wl_proxy_destroy(st->frame_cb);
    destroy_proxy_req(st->deco, 0u, 1u);
    destroy_proxy_req(st->frac_scale, 0u, 1u);
    destroy_proxy_req(st->viewport, 0u, 1u);
    destroy_proxy_req(st->xdg_toplevel, 0u, 1u);
    destroy_proxy_req(st->xdg_surface, 0u, 1u);
    destroy_proxy_req(st->surface, 0u, 1u);

    if (g_wl.window_count == 0u) {
        conn_teardown();
    } else if (g_wl.display) {
        wl_display_flush(g_wl.display);
    }

    if (st->wake_fd >= 0) close(st->wake_fd);
    free(st);
}

uint32_t hlinw_poll_events(void *win, uint32_t timeout_ms, uint32_t *ring_out_ptr, uint64_t ring_out_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.display) return 0u;

    clear_delivered_payloads(st);

    while (!wl_display_get_error(g_wl.display) && wl_display_prepare_read(g_wl.display) != 0) {
        wl_display_dispatch_pending(g_wl.display);
    }
    if (wl_display_get_error(g_wl.display)) {
        // The compositor is gone, and every window with it.
        if (ring_out_len < EV_WORDS) return 0u;
        memset(ring_out_ptr, 0, EV_WORDS * sizeof(uint32_t));
        ring_out_ptr[0] = EV_CLOSE_REQ;
        return 1u;
    }
    wl_display_flush(g_wl.display);

    int repeat_in_ms = key_repeat_in_ms();
    if (repeat_in_ms >= 0 && (uint32_t)repeat_in_ms < timeout_ms) timeout_ms = (uint32_t)repeat_in_ms;

    if (st->ring_count == 0u) {
        size_t n_extra = 0;
        for (ClipRecv *r = g_wl.recvs; r; r = r->next) n_extra++;
        for (ClipSend *s = g_wl.sends; s; s = s->next) n_extra++;
        size_t base_nfds = 2u + EXTRA_FDS;
        size_t total_nfds = base_nfds + n_extra;

        struct pollfd stack_fds[64];
        struct pollfd *fds = total_nfds <= 64u ? stack_fds
            : (struct pollfd *)malloc(total_nfds * sizeof(struct pollfd));
        if (!fds) {
            fds = stack_fds;
            total_nfds = base_nfds;
        }

        fds[0].fd = wl_display_get_fd(g_wl.display);
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = st->wake_fd;
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        // poll skips a negative descriptor.
        for (uint32_t i = 0u; i < EXTRA_FDS; i++) {
            fds[2 + i].fd = st->extra_fds[i];
            fds[2 + i].events = POLLIN;
            fds[2 + i].revents = 0;
        }
        size_t idx = base_nfds;
        for (ClipRecv *r = g_wl.recvs; r && idx < total_nfds; r = r->next) {
            fds[idx].fd = r->fd;
            fds[idx].events = POLLIN;
            fds[idx].revents = 0;
            idx++;
        }
        for (ClipSend *s = g_wl.sends; s && idx < total_nfds; s = s->next) {
            fds[idx].fd = s->fd;
            fds[idx].events = POLLOUT;
            fds[idx].revents = 0;
            idx++;
        }

        int rc = poll(fds, (nfds_t)idx, (int)timeout_ms);
        // What is on the extra descriptor is its owner's to read: the event only says so.
        for (uint32_t i = 0u; rc > 0 && i < EXTRA_FDS; i++) {
            if (fds[2 + i].revents & (POLLIN | POLLHUP | POLLERR)) {
                push_event(st, EV_WAKE_SOURCE, i, 0, 0, 0);
            }
        }
        if (rc > 0 && (fds[0].revents & POLLIN)) {
            wl_display_read_events(g_wl.display);
            wl_display_dispatch_pending(g_wl.display);
        } else {
            wl_display_cancel_read(g_wl.display);
        }
        if (rc > 0 && (fds[1].revents & POLLIN)) {
            uint64_t val = 0;
            ssize_t _r = fd_read_bytes(st->wake_fd, &val, sizeof(val));
            (void)_r;
            push_event(st, EV_FRAME_TICK, 0, 0, 0, 0);
        }
        if (fds != stack_fds) free(fds);
        if (g_wl.sends) pump_clip_sends();
        if (g_wl.recvs) pump_clip_recvs();
        pump_key_repeat();
    } else {
        wl_display_cancel_read(g_wl.display);
        if (g_wl.sends) pump_clip_sends();
        if (g_wl.recvs) pump_clip_recvs();
    }

    arm_frame_callback(st);

    uint64_t max_ev = ring_out_len / EV_WORDS;
    uint32_t emitted = 0u;
    while (st->ring_count > 0u && (uint64_t)emitted < max_ev) {
        uint32_t slot = st->ring_head;
        memcpy(&ring_out_ptr[(uint64_t)emitted * EV_WORDS], &st->ring[slot * EV_WORDS], EV_WORDS * sizeof(uint32_t));
        st->delivered_payload[emitted] = st->ring_payload[slot];
        st->delivered_payload_len[emitted] = st->ring_payload_len[slot];
        st->ring_payload[slot] = NULL;
        st->ring_payload_len[slot] = 0u;
        st->ring_head = (st->ring_head + 1u) % RING_CAP;
        st->ring_count -= 1u;
        emitted += 1u;
    }
    st->delivered_count = emitted;
    return emitted;
}

uint32_t hlinw_event_payload(void *win, uint32_t index, uint8_t *out_ptr, uint64_t out_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || index >= st->delivered_count) return 0u;
    uint32_t n = st->delivered_payload_len[index];
    if (n == 0u || !st->delivered_payload[index]) return 0u;
    if (!out_ptr || out_len < (uint64_t)n) return n;
    memcpy(out_ptr, st->delivered_payload[index], n);
    return n;
}

// Asks when the frame about to be committed is on screen. With `again` the frame asked about before
// never was committed, and its question goes with this one. A compositor that stopped answering
// loses the oldest question.
void hlinw_expect_presented(void *win, uint64_t frame, uint32_t again) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.presentation) return;
    Feedback *slot = &st->feedback[0];
    for (uint32_t i = 0; i < MAX_FEEDBACK; i++) {
        Feedback *f = &st->feedback[i];
        if (again && f->proxy && f->frame == st->expected) {
            f->frame = st->expected = frame;
            return;
        }
        if (slot->proxy && (!f->proxy || f->frame < slot->frame)) slot = f;
    }
    if (slot->proxy) wl_proxy_destroy(slot->proxy);
    slot->proxy = wl_proxy_marshal_flags(
        g_wl.presentation, WP_PRESENTATION_FEEDBACK, &wp_presentation_feedback_iface, 1u, 0u, st->surface, NULL);
    slot->frame = st->expected = frame;
    slot->win = st;
    if (slot->proxy) wl_proxy_add_listener(slot->proxy, feedback_listener, slot);
}

// Takes the answers since the last call, 5 words each: the frame, when it was on screen (or 0),
// when this window heard, and the display's measured and nominal refresh periods (or 0), all in
// microseconds of CLOCK_MONOTONIC.
uint32_t hlinw_presented(void *win, uint64_t *out_ptr, uint64_t out_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || out_len < sizeof(st->shown) / sizeof(st->shown[0])) return 0u;
    uint32_t count = st->shown_count;
    memcpy(out_ptr, st->shown, count * SHOWN_WORDS * sizeof(uint64_t));
    st->shown_count = 0u;
    return count;
}

void hlinw_report_drawing(const uint8_t *message, uint64_t len) {
    (void)write(STDERR_FILENO, message, len);
}

void hlinw_set_title(void *win, const uint8_t *title_ptr, uint64_t title_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !st->xdg_toplevel) return;
    char buf[256];
    uint64_t n = title_len < 255u ? title_len : 255u;
    if (n > 0u) memcpy(buf, title_ptr, (size_t)n);
    buf[n] = '\0';
    wl_proxy_marshal_flags(st->xdg_toplevel, TL_SET_TITLE, NULL, wl_proxy_get_version(st->xdg_toplevel), 0u, buf);
}

void hlinw_window_command(void *win, uint32_t command) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !st->xdg_toplevel || !g_wl.display) return;
    struct wl_proxy *tl = st->xdg_toplevel;
    uint32_t v = wl_proxy_get_version(tl);
    int maximized = (st->win_state & WIN_MAXIMIZED) != 0u;
    switch (command) {
        case CMD_MINIMIZE:
            wl_proxy_marshal_flags(tl, TL_SET_MINIMIZED, NULL, v, 0u);
            break;
        case CMD_TOGGLE_MAXIMIZE:
        case CMD_TITLEBAR_DOUBLE_CLICK:
            wl_proxy_marshal_flags(tl, maximized ? TL_UNSET_MAXIMIZED : TL_SET_MAXIMIZED, NULL, v, 0u);
            break;
        case CMD_ENTER_FULLSCREEN:
            wl_proxy_marshal_flags(tl, TL_SET_FULLSCREEN, NULL, v, 0u, NULL);
            break;
        case CMD_EXIT_FULLSCREEN:
            wl_proxy_marshal_flags(tl, TL_UNSET_FULLSCREEN, NULL, v, 0u);
            break;
        case CMD_BEGIN_MOVE:
            // Valid only in answer to a pointer press; the compositor then owns the pointer
            // until release, so the app sees a pointer leave and no release.
            if (g_wl.seat) wl_proxy_marshal_flags(tl, TL_MOVE, NULL, v, 0u, g_wl.seat, g_wl.press_serial);
            break;
        case CMD_WINDOW_MENU:
            if (g_wl.seat) {
                wl_proxy_marshal_flags(tl, TL_SHOW_WINDOW_MENU, NULL, v, 0u, g_wl.seat, g_wl.press_serial,
                                       (int32_t)st->pointer_x, (int32_t)st->pointer_y);
            }
            break;
        case CMD_INTEGRATED_TITLEBAR_ON:
        case CMD_INTEGRATED_TITLEBAR_OFF:
            st->integrated_titlebar = (command == CMD_INTEGRATED_TITLEBAR_ON);
            request_decoration_mode(st);
            break;
        default:
            break;
    }
    wl_display_flush(g_wl.display);
}

void hlinw_set_min_size(void *win, uint32_t width, uint32_t height) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !st->xdg_toplevel) return;
    wl_proxy_marshal_flags(st->xdg_toplevel, TL_SET_MIN_SIZE, NULL, wl_proxy_get_version(st->xdg_toplevel), 0u,
                           (int32_t)width, (int32_t)height);
    // Size limits are double-buffered state: they apply with the next wl_surface.commit.
}

void hlinw_set_cursor(void *win, uint32_t cursor_kind) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st) return;
    st->app_cursor = cursor_kind;
    // Over a resize edge the edge's cursor stays; the app's returns when the pointer leaves it.
    if (st->resize_edge == 0u && g_wl.cursor_dev && g_wl.display) {
        apply_cursor(st);
        wl_display_flush(g_wl.display);
    }
}

void hlinw_set_ime_active(void *win, uint32_t active) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.text_input || !g_wl.display) return;
    // zwp_text_input_v3.enable (1) / disable (2), then commit (7)
    wl_proxy_marshal_flags(g_wl.text_input, active ? 1u : 2u, NULL, 1u, 0u);
    wl_proxy_marshal_flags(g_wl.text_input, 7u, NULL, 1u, 0u);
    wl_display_flush(g_wl.display);
}

void hlinw_set_ime_rect(void *win, int32_t x, int32_t y, int32_t w, int32_t h) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.text_input || !g_wl.display) return;
    // zwp_text_input_v3.set_cursor_rectangle (opcode 6), then commit (7)
    wl_proxy_marshal_flags(g_wl.text_input, 6u, NULL, 1u, 0u, x, y, w > 0 ? w : 1, h > 0 ? h : 1);
    wl_proxy_marshal_flags(g_wl.text_input, 7u, NULL, 1u, 0u);
    wl_display_flush(g_wl.display);
}

int32_t hlinw_clipboard_set(void *win, const uint8_t *utf8_ptr, uint64_t utf8_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st) return -1;
    if (utf8_len > (uint64_t)CLIPBOARD_LIMIT) {
        fprintf(stderr, "ui_host_linux: clipboard copy refused: %llu bytes exceeds %u-byte limit\n",
                (unsigned long long)utf8_len, CLIPBOARD_LIMIT);
        return -3;
    }
    ClipBlob *blob = clip_blob_new(utf8_ptr, utf8_len);
    if (!blob) return -4;
    clip_blob_unref(g_wl.clip_blob);
    g_wl.clip_blob = blob;
    g_wl.clip_self_owned = 1;

    if (!g_wl.data_mgr || !g_wl.data_dev || !g_wl.display) return 0;
    if (g_wl.data_src) {
        destroy_proxy_req(g_wl.data_src, 1u, 1u);
        g_wl.data_src = NULL;
    }
    // wl_data_device_manager.create_data_source (opcode 0)
    g_wl.data_src = wl_proxy_marshal_flags(
        g_wl.data_mgr, 0u, &wl_data_source_interface, wl_proxy_get_version(g_wl.data_mgr), 0u, NULL);
    if (!g_wl.data_src) return -2;
    wl_proxy_add_listener(g_wl.data_src, data_source_listener, &g_wl);
    // wl_data_source.offer (opcode 0)
    uint32_t sv = wl_proxy_get_version(g_wl.data_src);
    wl_proxy_marshal_flags(g_wl.data_src, 0u, NULL, sv, 0u, "text/plain;charset=utf-8");
    wl_proxy_marshal_flags(g_wl.data_src, 0u, NULL, sv, 0u, "UTF8_STRING");
    wl_proxy_marshal_flags(g_wl.data_src, 0u, NULL, sv, 0u, "text/plain");
    // wl_data_device.set_selection (opcode 1)
    wl_proxy_marshal_flags(g_wl.data_dev, 1u, NULL, wl_proxy_get_version(g_wl.data_dev), 0u, g_wl.data_src, g_wl.last_serial);
    wl_display_flush(g_wl.display);
    return 0;
}

int32_t hlinw_clipboard_request(void *win) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st) return -1;
    if (g_wl.clip_self_owned && g_wl.clip_blob) {
        if (g_wl.clip_blob->len == 0u) {
            push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_EMPTY, 0u, 0u, 0u);
        } else {
            push_event_payload(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_OK, 0u, 0u, 0u,
                               g_wl.clip_blob->data, (uint32_t)g_wl.clip_blob->len);
        }
        return 0;
    }
    if (!g_wl.selection_offer || !g_wl.display) {
        push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_EMPTY, 0u, 0u, 0u);
        return 0;
    }
    const char *mime = offer_mime(g_wl.selection_offer->best_rank);
    if (!mime) {
        push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_EMPTY, 0u, 0u, 0u);
        return 0;
    }
    int fds[2] = { -1, -1 };
    if (pipe2(fds, O_CLOEXEC) != 0) {
        push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_FAILED, 0u, 0u, 0u);
        return -2;
    }
    int flags = fcntl(fds[0], F_GETFL, 0);
    if (flags < 0 || fcntl(fds[0], F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fds[0]);
        close(fds[1]);
        push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_FAILED, 0u, 0u, 0u);
        return -2;
    }
    ClipRecv *r = (ClipRecv *)calloc(1, sizeof(ClipRecv));
    if (!r) {
        close(fds[0]);
        close(fds[1]);
        push_event(st, EV_CLIPBOARD_PASTE, CLIP_PASTE_FAILED, 0u, 0u, 0u);
        return -2;
    }
    // wl_data_offer.receive (opcode 1)
    wl_proxy_marshal_flags(g_wl.selection_offer->proxy, 1u, NULL,
                           wl_proxy_get_version(g_wl.selection_offer->proxy), 0u, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(g_wl.display);

    r->fd = fds[0];
    r->win = st;
    r->limit = CLIPBOARD_LIMIT;
    r->next = g_wl.recvs;
    g_wl.recvs = r;
    return 0;
}

uint32_t hlinw_sync_sublayers(void *win, const uint32_t *layers_ptr, uint64_t layers_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.compositor || !g_wl.subcompositor || !st->surface) return 0u;

    uint64_t want = layers_len / 8u;
    if (want > MAX_SUBLAYERS) want = MAX_SUBLAYERS;

    // Tear down excess sublayers.
    while (st->sublayer_count > (uint32_t)want) {
        st->sublayer_count -= 1u;
        SublayerSlot *s = &st->sublayers[st->sublayer_count];
        destroy_proxy_req(s->subsurface, 0u, 1u);
        destroy_proxy_req(s->surface, 0u, 1u);
        s->subsurface = NULL;
        s->surface = NULL;
    }
    // Create missing wl_subsurface slots and position each one.
    while (st->sublayer_count < (uint32_t)want) {
        SublayerSlot *s = &st->sublayers[st->sublayer_count];
        s->surface = wl_proxy_marshal_flags(
            g_wl.compositor, 0u, &wl_surface_interface, wl_proxy_get_version(g_wl.compositor), 0u, NULL);
        s->subsurface = s->surface ? wl_proxy_marshal_flags(
            g_wl.subcompositor, 1u, &wl_subsurface_interface, 1u, 0u, NULL, s->surface, st->surface) : NULL;
        st->sublayer_count += 1u;
    }
    for (uint32_t i = 0; i < st->sublayer_count; i++) {
        const uint32_t *w = &layers_ptr[(uint64_t)i * 8u];
        st->sublayers[i].layer_id = w[0];
        float fx = 0.0f, fy = 0.0f;
        memcpy(&fx, &w[1], sizeof(fx));
        memcpy(&fy, &w[2], sizeof(fy));
        if (st->sublayers[i].subsurface) {
            // wl_subsurface.set_position (opcode 1)
            wl_proxy_marshal_flags(st->sublayers[i].subsurface, 1u, NULL, 1u, 0u, (int32_t)fx, (int32_t)fy);
        }
    }
    return st->sublayer_count;
}

// A descriptor the event pump also waits on (-1 for none): data on it ends the wait with an
// EV_WAKE_SOURCE event.
void hlinw_set_wake_source(void *win, uint32_t slot, int32_t fd) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (st && slot < EXTRA_FDS) st->extra_fds[slot] = fd;
}

// Brings the window forward with an xdg-activation token (from a notification click). A
// compositor without the protocol, or an empty token, leaves the window where it is.
void hlinw_activate(void *win, const uint8_t *token_ptr, uint64_t token_len) {
    LinuxWinState *st = (LinuxWinState *)win;
    if (!st || !g_wl.activation || !g_wl.display || !st->surface || !token_ptr || token_len == 0u || token_len > 1023u) return;
    char token[1024];
    memcpy(token, token_ptr, token_len);
    token[token_len] = 0;
    wl_proxy_marshal_flags(g_wl.activation, XDG_ACTIVATION_ACTIVATE, NULL, 1u, 0u, token, st->surface);
    wl_display_flush(g_wl.display);
}

// ============================================================================
// A non-blocking unix stream socket to the session bus. The D-Bus protocol on it is spoken in
// Hirsel (ui_host_linux/dbus.hirsel); this is only the descriptor. glibc's socket calls are
// not among the admitted imports, so they go through syscall().
// ============================================================================

typedef struct LinuxBus {
    int fd;
} LinuxBus;

// 1 inside a Flatpak sandbox, which always has /.flatpak-info.
uint32_t hlinw_in_flatpak(void) {
    return syscall(SYS_access, "/.flatpak-info", F_OK) == 0 ? 1u : 0u;
}

void *hlinw_bus_open(void) {
    LinuxBus *bus = (LinuxBus *)calloc(1, sizeof(LinuxBus));
    if (bus) bus->fd = -1;
    return bus;
}

// Connects to the socket at `path` (a leading '@' names an abstract socket), or with no
// path to the user's session bus at /run/user/<uid>/bus. 1 when connected.
uint32_t hlinw_bus_connect(void *handle, const uint8_t *path_ptr, uint64_t path_len) {
    LinuxBus *bus = (LinuxBus *)handle;
    if (!bus) return 0u;
    if (bus->fd >= 0) {
        close(bus->fd);
        bus->fd = -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t n = 0;
    if (path_ptr && path_len > 0u) {
        if (path_len >= sizeof(addr.sun_path)) return 0u;
        memcpy(addr.sun_path, path_ptr, path_len);
        n = (size_t)path_len;
        if (addr.sun_path[0] == '@') addr.sun_path[0] = 0;
    } else {
        long uid = syscall(SYS_getuid);
        int w = snprintf(addr.sun_path, sizeof(addr.sun_path), "/run/user/%ld/bus", uid);
        if (w <= 0 || (size_t)w >= sizeof(addr.sun_path)) return 0u;
        n = (size_t)w;
    }
    int fd = (int)syscall(SYS_socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0u;
    size_t addr_len = offsetof(struct sockaddr_un, sun_path) + n + (addr.sun_path[0] == 0 ? 0u : 1u);
    if (syscall(SYS_connect, fd, &addr, addr_len) != 0) {
        close(fd);
        return 0u;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return 0u;
    }
    bus->fd = fd;
    return 1u;
}

// The descriptor, for `hlinw_set_wake_source`; -1 when not connected.
int32_t hlinw_bus_fd(void *handle) {
    LinuxBus *bus = (LinuxBus *)handle;
    return bus ? bus->fd : -1;
}

// Writes what the socket takes now. The count written (0 when it would block), -1 when the
// connection is gone.
int32_t hlinw_bus_send(void *handle, const uint8_t *ptr, uint64_t len) {
    LinuxBus *bus = (LinuxBus *)handle;
    if (!bus || bus->fd < 0) return -1;
    if (!ptr || len == 0u) return 0;
    if (len > 0x7fffffffu) len = 0x7fffffffu;
    long r = syscall(SYS_sendto, bus->fd, ptr, (size_t)len, MSG_NOSIGNAL | MSG_DONTWAIT, NULL, 0);
    if (r >= 0) return (int32_t)r;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    close(bus->fd);
    bus->fd = -1;
    return -1;
}

// Reads what has arrived. The count read (0 when nothing has), -1 when the connection is
// gone.
int32_t hlinw_bus_recv(void *handle, uint8_t *out_ptr, uint64_t out_len) {
    LinuxBus *bus = (LinuxBus *)handle;
    if (!bus || bus->fd < 0) return -1;
    if (!out_ptr || out_len == 0u) return 0;
    if (out_len > 0x7fffffffu) out_len = 0x7fffffffu;
    long r = syscall(SYS_recvfrom, bus->fd, out_ptr, (size_t)out_len, MSG_DONTWAIT, NULL, NULL);
    if (r > 0) return (int32_t)r;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    close(bus->fd);
    bus->fd = -1;
    return -1;
}

// Waits up to `ms` for the bus to have something to read: 1 when it has, 0 when the
// time ran out, -1 when the connection is gone.
int32_t hlinw_bus_wait(void *handle, uint32_t ms) {
    LinuxBus *bus = (LinuxBus *)handle;
    if (!bus || bus->fd < 0) return -1;
    struct pollfd p = { .fd = bus->fd, .events = POLLIN, .revents = 0 };
    int r = poll(&p, 1, (int)(ms > 60000u ? 60000u : ms));
    if (r > 0) return 1;
    return 0;
}

void hlinw_bus_close(void *handle) {
    LinuxBus *bus = (LinuxBus *)handle;
    if (!bus) return;
    if (bus->fd >= 0) close(bus->fd);
    free(bus);
}
