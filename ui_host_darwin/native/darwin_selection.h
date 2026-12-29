// The document archive runs on the Any lane. It cannot borrow a window
// pointer, touch AppKit, or turn a caller-supplied path into a file handle.
// Publish a file panel's immutable URLs only while its result is in the
// current poll batch. Retain the array under the lock, do all I/O outside.
#include <stdatomic.h>

typedef struct Selection {
    struct Selection *next;
    uint32_t window_id, request, writable;
    BOOL folder;
    id urls, transferred;
} Selection;

static atomic_flag selection_lock = ATOMIC_FLAG_INIT;
static Selection *selections;

static void lock_selections(void) {
    while (atomic_flag_test_and_set_explicit(&selection_lock, memory_order_acquire)) {}
}

static void unlock_selections(void) {
    atomic_flag_clear_explicit(&selection_lock, memory_order_release);
}

static void publish_selection(Selection *s) {
    if (!s) return;
    lock_selections();
    s->next = selections;
    selections = s;
    unlock_selections();
}

// AppKit opens an implicit security scope on each panel result. A claimed
// document, player or folder takes an independent scope for its lifetime.
static void end_panel_access(id urls) {
    uint64_t n = SEND0(uint64_t, urls, "count");
    for (uint64_t i = 0; i < n; ++i) {
        id url = SEND1(id, urls, "objectAtIndex:", uint64_t, i);
        SEND0(void, url, "stopAccessingSecurityScopedResource");
    }
}

static void free_selection(Selection *s) {
    if (!s) return;
    lock_selections();
    Selection **at = &selections;
    while (*at && *at != s) at = &(*at)->next;
    if (*at) *at = s->next;
    unlock_selections();
    end_panel_access(s->urls);
    SEND0(void, s->transferred, "release");
    MSG0(void, s->urls, sel_registerName("release"));
    free(s);
}

// Index the actual NSURL instances from the pasteboard or Launch Services
// outside the lock. A transferred file can never satisfy a dialog request.
static Selection *transfer_selection(uint32_t window_id, id urls) {
    id index = SEND0(id, objc_getClass("NSMutableDictionary"), "dictionary");
    uint64_t n = SEND0(uint64_t, urls, "count");
    for (uint64_t i = 0; i < n; ++i) {
        id url = array_at(urls, i);
        if (!SEND0(BOOL, url, "isFileURL")) continue;
        id name = SEND0(id, url, "path");
        if (name) SEND2(void, index, "setObject:forKey:", id, url, id, name);
    }
    if (!SEND0(uint64_t, index, "count")) return NULL;
    Selection *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->window_id = window_id;
    s->urls = SEND0(id, SEND0(id, index, "allValues"), "retain");
    s->transferred = SEND0(id, index, "copy");
    return s;
}

static id copy_transfer(id self, SEL cmd, uint32_t window_id, id name) {
    (void)self; (void)cmd;
    if (!name) return NULL;
    id result = NULL;
    lock_selections();
    for (Selection *s = selections; s; s = s->next) {
        if (s->window_id != window_id || !s->transferred) continue;
        id url = SEND1(id, s->transferred, "objectForKey:", id, name);
        if (url) { result = SEND0(id, url, "retain"); break; }
    }
    unlock_selections();
    return result;
}

// Private archive-to-archive operation. A document retains its own URL
// and can outlive both the originating batch and its DarwinWindow.
static id copy_panel_url(uint32_t window_id, uint32_t request, uint32_t index,
                         uint32_t *writable, BOOL folder) {
    id urls = NULL;
    lock_selections();
    for (Selection *s = selections; s; s = s->next) {
        if (s->transferred || s->window_id != window_id || s->request != request || s->folder != folder) continue;
        urls = MSG0(id, s->urls, sel_registerName("retain"));
        if (writable) *writable = s->writable;
        break;
    }
    unlock_selections();
    id result = NULL;
    if (index < MSG0(uint64_t, urls, sel_registerName("count"))) {
        id url = MSG1(id, urls, sel_registerName("objectAtIndex:"), uint64_t, index);
        if (MSG0(BOOL, url, sel_registerName("isFileURL")))
            result = MSG0(id, url, sel_registerName("retain"));
    }
    MSG0(void, urls, sel_registerName("release"));
    return result;
}

__attribute__((visibility("hidden"))) void *hdarw_copy_selected_url(uint32_t window_id, uint32_t request, uint32_t index, uint32_t *writable) {
    return copy_panel_url(window_id, request, index, writable, 0);
}

static id copy_folder_url(uint32_t window_id, uint32_t request, uint32_t index) {
    return copy_panel_url(window_id, request, index, NULL, 1);
}
