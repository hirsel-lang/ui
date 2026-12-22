// Make a PDFDocument on any thread. The window archive shows it on the AppKit thread.
#include <string.h>
#include "hdarpr_abi.h"
#include "darwin_bitmap.h"
#include "darwin_services.h"

HIRSEL_ABI_TEXT

#define PAYLOAD_LIMIT (64u * 1024u * 1024u)

static BOOL hold(uint32_t window, uint32_t request, id pdf) {
    const DarwinServicesV1 *host = window_services();
    return pdf && host && host->hold_document(window, request, pdf);
}

uint32_t hdarpr_pdf(uint32_t window, uint32_t request, const uint8_t *data, uint64_t len) {
    if (!data || len < 5 || len > PAYLOAD_LIMIT || memcmp(data, "%PDF-", 5)) return 0;
    void *pool = objc_autoreleasePoolPush();
    id pdf = SEND1(id, SEND0(id, FRAMEWORK_CLASS(PDFDocument), "alloc"), "initWithData:", id, data_of(data, len));
    BOOL ok = hold(window, request, pdf);
    SEND0(void, pdf, "release");
    objc_autoreleasePoolPop(pool);
    return ok;
}

uint32_t hdarpr_image(uint32_t window, uint32_t request, const uint32_t *pixels, uint64_t count,
                      uint32_t base, uint32_t w, uint32_t h) {
    if (!pixels || !w || !h || w > 4096 || h > 4096 || (uint64_t)base + w * h > count) return 0;
    void *pool = objc_autoreleasePoolPush();
    id bitmap = new_bitmap(w, h);
    uint8_t *data = SEND0(uint8_t *, bitmap, "bitmapData");
    BOOL ok = 0;
    if (data && SEND0(long, bitmap, "bytesPerRow") == w * 4) {
        memcpy(data, pixels + base, w * h * 4);
        CGSize size = {w, h};
        id image = SEND1(id, SEND0(id, objc_getClass("NSImage"), "alloc"), "initWithSize:", CGSize, size);
        SEND1(void, image, "addRepresentation:", id, bitmap);
        id page = SEND1(id, SEND0(id, FRAMEWORK_CLASS(PDFPage), "alloc"), "initWithImage:", id, image);
        id pdf = SEND0(id, FRAMEWORK_CLASS(PDFDocument), "new");
        if (page && pdf) {
            SEND2(void, pdf, "insertPage:atIndex:", id, page, uint64_t, 0);
            ok = hold(window, request, pdf);
        }
        SEND0(void, pdf, "release");
        SEND0(void, page, "release");
        SEND0(void, image, "release");
    }
    SEND0(void, bitmap, "release");
    objc_autoreleasePoolPop(pool);
    return ok;
}
