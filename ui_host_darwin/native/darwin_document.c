// Optional DarwinDocuments authority. A Document comes from an Open or
// Save selection, a received Drop/OpenFiles, or a read-only bookmark.
#include "hdard_abi.h"
#include "darwin_scope.h"

HIRSEL_ABI_TEXT

typedef ScopedItem Document;

void *hdard_selected(uint32_t window_id, uint32_t request, uint32_t index) {
    void *pool = objc_autoreleasePoolPush();
    uint32_t writable = 0;
    const DarwinServicesV1 *host = window_services();
    id url = host ? host->copy_selection(window_id, request, index, &writable) : NULL;
    Document *doc = open_item(url, writable, 0, 0);
    objc_autoreleasePoolPop(pool);
    return doc;
}

void *hdard_transferred(uint32_t window_id, const uint8_t *name, uint64_t len) {
    if (!name || !len || len > 65536 || memchr(name, 0, len)) return NULL;
    void *pool = objc_autoreleasePoolPush();
    Class host = objc_getClass("hdarw_HirselView");
    SEL lookup = sel_registerName("hdarwCopyTransferredURL:matching:");
    id url = NULL;
    if (SEND1(BOOL, host, "respondsToSelector:", SEL, lookup))
        url = MSG2(id, host, lookup, uint32_t, window_id, id, auto_nsstring(name, len));
    Document *doc = open_item(url, 0, 0, 0);
    objc_autoreleasePoolPop(pool);
    return doc;
}

uint32_t hdard_bookmark(void *handle, uint8_t *dst, uint64_t cap) {
    return item_bookmark(handle, dst, cap);
}

void *hdard_reopen(const uint8_t *src, uint64_t len, uint32_t *stale, uint64_t words) {
    return reopen_item(src, len, stale, words, 0);
}

void hdard_release(void *handle) {
    release_item(handle);
}

uint32_t hdard_writable(void *handle) {
    Document *doc = handle;
    return doc && doc->writable;
}

int64_t hdard_size(void *handle) {
    Document *doc = handle;
    struct stat info;
    if (!doc || doc->fd < 0 || fstat(doc->fd, &info)) return -1;
    return info.st_size;
}

int64_t hdard_read(void *handle, uint8_t *out, uint64_t cap) {
    Document *doc = handle;
    return doc ? read_item(doc->fd, out, cap) : -1;
}

uint32_t hdard_write(void *handle, const uint8_t *src, uint64_t len) {
    Document *doc = handle;
    if (!doc || !doc->writable) return 0;
    void *pool = objc_autoreleasePoolPush();
    id data = data_of(src, len);
    // NSDataWritingAtomic. A failed write must not truncate an existing document.
    BOOL written = SEND3(BOOL, data, "writeToURL:options:error:", id, doc->url, uint64_t, 1, id *, NULL);
    objc_autoreleasePoolPop(pool);
    return written;
}
