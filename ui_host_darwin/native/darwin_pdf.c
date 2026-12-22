// PDFKit's text interface is usable without starting the window host.
#include <string.h>
#include "hdarpd_abi.h"
#include "darwin_objc.h"

HIRSEL_ABI_TEXT

// A private document per call. This worker API shares neither the view
// registry nor the PDFDocument used to draw an open preview.
static int64_t page_text(id doc, uint8_t *dst, uint64_t cap) {
    if (!doc || SEND0(BOOL, doc, "isEncrypted") || SEND0(BOOL, doc, "isLocked") ||
        !SEND0(BOOL, doc, "allowsCopying")) return -1;
    uint64_t count = SEND0(uint64_t, doc, "pageCount"), used = 0;
    if (!count || count > 256) return -1;
    for (uint64_t i = 0; i < count && used < cap; i++) {
        void *pool = objc_autoreleasePoolPush();
        id page = SEND1(id, doc, "pageAtIndex:", uint64_t, i);
        if (!page || SEND0(uint64_t, page, "numberOfCharacters") > 1048576) {
            objc_autoreleasePoolPop(pool);
            return -1;
        }
        id text = SEND0(id, page, "string");
        id data = SEND1(id, text, "dataUsingEncoding:", uint64_t, 4);
        uint64_t bytes = SEND0(uint64_t, data, "length");
        const uint8_t *src = SEND0(const uint8_t *, data, "bytes");
        if (bytes && src) {
            if (used && used < cap) dst[used++] = '\n';
            uint64_t take = bytes < cap - used ? bytes : cap - used;
            while (take && take < bytes && (src[take] & 0xC0) == 0x80) take--;
            if (take) memcpy(dst + used, src, (size_t)take);
            used += take;
            if (take < bytes) {
                objc_autoreleasePoolPop(pool);
                break;
            }
        }
        objc_autoreleasePoolPop(pool);
    }
    return (int64_t)used;
}

int64_t hdarpd_pdf_text(const uint8_t *src, uint64_t len, uint8_t *dst, uint64_t cap) {
    if (!src || len < 5 || len > 8388608 || memcmp(src, "%PDF-", 5) ||
        !dst || !cap || cap > 1048576) return -1;
    void *pool = objc_autoreleasePoolPush();
    id buffer = SEND2(id, objc_getClass("NSData"), "dataWithBytes:length:", const void *, src, uint64_t, len);
    id doc = SEND1(id, SEND0(id, FRAMEWORK_CLASS(PDFDocument), "alloc"), "initWithData:", id, buffer);
    int64_t n = page_text(doc, dst, cap);
    SEND0(void, doc, "release");
    objc_autoreleasePoolPop(pool);
    return n;
}
