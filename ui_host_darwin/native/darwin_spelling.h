// NSSpellChecker uses UTF-16. The editor, its undo history and the
// application all work in UTF-8 bytes. Never return a partial scalar.
#pragma once

uint32_t hdarw_check_spelling(void *win, const uint8_t *input, uint64_t len, uint32_t *out, uint64_t capacity) {
    DarwinWinState *st = (DarwinWinState *)win;
    if (!st || !st->window || st->closed || !input || !len || len > 32768u || !out || capacity < 2)
        return UINT32_MAX;
    void *pool = objc_autoreleasePoolPush();
    id string = make_nsstring(input, len);
    id checker = SEND0(id, objc_getClass("NSSpellChecker"), "sharedSpellChecker");
    uint32_t count = string && checker ? 0u : UINT32_MAX;
    uint64_t units = SEND0(uint64_t, string, "length");
    uint64_t at = 0;
    while (at < units && count < 128u && (uint64_t)count * 2u + 2u <= capacity) {
        NSRange range = SEND2(NSRange, checker, "checkSpellingOfString:startingAt:", id, string, int64_t, (int64_t)at);
        if (!range.length || range.location < at || range.location >= units ||
            range.length > units - range.location) break;
        at = range.location + range.length;
        if (!scalar_boundary(string, range.location) || !scalar_boundary(string, at)) continue;
        out[count * 2u] = utf8_offset(string, range.location);
        out[count * 2u + 1u] = utf8_offset(string, at);
        count++;
    }
    SEND0(void, string, "release");
    objc_autoreleasePoolPop(pool);
    return count;
}

uint32_t hdarw_spelling_guesses(void *win, const uint8_t *input, uint64_t len, uint8_t *out, uint64_t capacity) {
    DarwinWinState *st = (DarwinWinState *)win;
    if (!st || !st->window || st->closed || !input || !len || len > 256u || !out || capacity < 4) return 0;
    void *pool = objc_autoreleasePoolPush();
    id string = make_nsstring(input, len);
    id checker = SEND0(id, objc_getClass("NSSpellChecker"), "sharedSpellChecker");
    WireOut words = {NULL, 0, 0, 1};
    if (string && checker) {
        NSRange range = {0, SEND0(uint64_t, string, "length")};
        id guesses = MSG4(id, checker, sel_registerName("guessesForWordRange:inString:language:inSpellDocumentWithTag:"),
                          NSRange, range, id, string, id, NULL, int64_t, 0);
        uint64_t count = SEND0(uint64_t, guesses, "count");
        if (count > 5) count = 5;
        out_u32(&words, (uint32_t)count);
        for (uint64_t i = 0; i < count; ++i) {
            out_nsstring(&words, SEND1(id, guesses, "objectAtIndex:", uint64_t, i));
        }
    }
    uint32_t size = words.ok && words.len <= capacity ? (uint32_t)words.len : 0;
    if (size) memcpy(out, words.p, size);
    free(words.p);
    SEND0(void, string, "release");
    objc_autoreleasePoolPop(pool);
    return size;
}
