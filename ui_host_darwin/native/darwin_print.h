// User-mediated AppKit printing. Only one print operation can be current
// on the AppKit thread. Keep its document alive until AppKit completes,
// including after the owning window closes. The delegate sees an id only.
#pragma once

static id printing, print_content;
static const char *did_print = "hdarwPrintFinished:success:contextInfo:";

static void print_finished(id self, SEL cmd, id operation, BOOL success, void *owner) {
    (void)self; (void)cmd;
    if (!printing || operation != printing) return;
    DarwinWinState *st = for_id((uint32_t)(uintptr_t)owner);
    if (st && st->sheet == operation) {
        st->sheet = NULL;
        push_event(st, EV_DIALOG, st->sheet_id, DIALOG_PRINT, success != 0, 0);
        SEND0(void, operation, "release");
        if (g_waiting) notify_wake();
    }
    id content = print_content;
    print_content = NULL;
    printing = NULL;
    SEND0(void, content, "release");
}

static id print_delegate(void) {
    static id delegate;
    if (delegate) return delegate;
    Class cls = objc_allocateClassPair(objc_getClass("NSObject"), "hdarw_HirselPrintDelegate", 0);
    if (!cls) return NULL;
    class_addMethod(cls, sel_registerName(did_print), (IMP)print_finished, "v@:@B^v");
    objc_registerClassPair(cls);
    delegate = SEND0(id, cls, "new");
    return delegate;
}

static BOOL print_sheet(DarwinWinState *st, uint32_t request, const uint8_t *title,
                        uint64_t len, id content, BOOL pdf) {
    if (!content || printing || !sheet_available(st, request) || len > 1024 ||
        (len && (!title || memchr(title, 0, len)))) return 0;
    id name = len ? SEND0(id, make_nsstring(title, len), "autorelease") : ns("");
    id delegate = print_delegate();
    Class cls = objc_getClass("NSPrintOperation");
    if (!name || !delegate || SEND0(id, cls, "currentOperation")) return 0;
    id info = SEND0(id, objc_getClass("NSPrintInfo"), "sharedPrintInfo");
    if (!info) return 0;
    id operation;
    if (pdf) {
        if (SEND0(BOOL, content, "isLocked") || !SEND0(BOOL, content, "allowsPrinting") ||
            !SEND0(uint64_t, content, "pageCount")) return 0;
        operation = SEND3(id, content, "printOperationForPrintInfo:scalingMode:autoRotate:",
                          id, info, int64_t, 2 /* scale down to fit */, BOOL, 1);
    } else {
        CGRect area = SEND0(CGRect, info, "imageablePageBounds");
        CGFloat width = area.size.width;
        if (!(width > 0 && width <= 65536)) width = 540;
        CGRect rect = {{0, 0}, {width, 10}};
        id view = SEND1(id, SEND0(id, objc_getClass("NSTextView"), "alloc"), "initWithFrame:", CGRect, rect);
        if (!view) return 0;
        SEND1(void, view, "setEditable:", BOOL, 0);
        SEND1(void, view, "setVerticallyResizable:", BOOL, 1);
        SEND1(void, view, "setString:", id, content);
        SEND0(void, view, "sizeToFit");
        content = SEND0(id, view, "autorelease");
        operation = SEND2(id, cls, "printOperationWithView:printInfo:", id, view, id, info);
    }
    if (!operation) return 0;
    if (len) SEND1(void, operation, "setJobTitle:", id, name);
    SEND1(void, operation, "setShowsPrintPanel:", BOOL, 1);
    SEND1(void, operation, "setShowsProgressPanel:", BOOL, 1);
    print_content = SEND0(id, content, "retain");
    printing = operation;
    st->sheet = SEND0(id, operation, "retain");
    st->sheet_id = request;
    ++st->sheet_generation;
    MSG4(void, operation, sel_registerName("runOperationModalForWindow:delegate:didRunSelector:contextInfo:"),
         id, st->window, id, delegate, SEL, sel_registerName(did_print), void *, (void *)(uintptr_t)st->window_id);
    return 1;
}

uint32_t hdarw_print_text(void *win, uint32_t request, const uint8_t *title, uint64_t title_len,
                          const uint8_t *text, uint64_t len) {
    if (!text || !len || len > HIRSEL_PLUGIN_MAX_BYTES || memchr(text, 0, len)) return 0;
    void *pool = objc_autoreleasePoolPush();
    id content = make_nsstring(text, len);
    BOOL ok = print_sheet(win, request, title, title_len, content, 0);
    SEND0(void, content, "release");
    objc_autoreleasePoolPop(pool);
    return ok;
}

// The print archive makes the PDFDocument on any thread, so only an app that prints one links
// PDFKit. It waits here for hdarw_print_document, which runs on the AppKit thread.
typedef struct {
    id document;
    uint32_t window_id, request;
} HeldDocument;

static _Atomic(HeldDocument *) held_document;

static void drop_document(HeldDocument *held) {
    if (!held) return;
    SEND0(void, held->document, "release");
    free(held);
}

static uint32_t hold_document(uint32_t window_id, uint32_t request, id document) {
    HeldDocument *held = malloc(sizeof(*held));
    if (!held) return 0;
    *held = (HeldDocument){SEND0(id, document, "retain"), window_id, request};
    drop_document(atomic_exchange(&held_document, held));
    return 1;
}

uint32_t hdarw_print_document(void *win, uint32_t request, const uint8_t *title, uint64_t title_len) {
    DarwinWinState *st = win;
    HeldDocument *held = atomic_exchange(&held_document, NULL);
    void *pool = objc_autoreleasePoolPush();
    BOOL ok = st && held && held->window_id == st->window_id && held->request == request &&
              print_sheet(st, request, title, title_len, held->document, 1);
    drop_document(held);
    objc_autoreleasePoolPop(pool);
    return ok;
}
