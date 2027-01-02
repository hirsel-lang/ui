// An installed system face at one optical size and weight. System fonts
// can be variable, or unavailable by PostScript name. Ask AppKit for the
// resolved paths and advances in memory, without packaging a font file.
#pragma once

extern id const NSFontVariationAttribute;
extern id const NSLigatureAttributeName;

typedef struct { uint64_t location, length; } GlyphRange;
typedef struct { uint32_t *p; uint64_t count, capacity; } FontWords;

static uint32_t float_word(double value) {
    float x = (float)value;
    uint32_t word;
    memcpy(&word, &x, sizeof word);
    return word;
}

static void ui_word(FontWords *out, uint32_t value) {
    if (out->count < out->capacity) out->p[out->count] = value;
    ++out->count;
}

static id ui_number(uint32_t n) {
    return SEND1(id, objc_getClass("NSNumber"), "numberWithUnsignedInt:", uint32_t, n);
}

static id ui_attribute(id key, id value) {
    return SEND2(id, objc_getClass("NSDictionary"), "dictionaryWithObject:forKey:", id, value, id, key);
}

static uint32_t ui_font_smoothing(void) {
    id prefs = SEND0(id, objc_getClass("NSUserDefaults"), "standardUserDefaults");
    id level = SEND1(id, prefs, "objectForKey:", id, ns("AppleFontSmoothing"));
    if (!level || !SEND1(int8_t, level, "respondsToSelector:", SEL, sel_registerName("integerValue"))) return 1;
    return SEND0(int64_t, level, "integerValue") != 0;
}

static id system_face(double size, uint32_t weight) {
    id fonts = objc_getClass("NSFont");
    id regular = SEND1(id, fonts, "systemFontOfSize:", double, size);
    if (!regular) return NULL;
    id axes = ui_attribute(ui_number(0x77676874u), ui_number(weight));  // 'wght'
    id desc = SEND0(id, regular, "fontDescriptor");
    id varied = SEND1(id, desc, "fontDescriptorByAddingAttributes:", id, ui_attribute(NSFontVariationAttribute, axes));
    return SEND2(id, fonts, "fontWithDescriptor:size:", id, varied, double, size);
}

static void ui_outline(FontWords *out, id path, double size) {
    uint64_t n = SEND0(uint64_t, path, "elementCount");
    ui_word(out, (uint32_t)n);
    for (uint64_t i = 0; i < n; ++i) {
        CGPoint points[3] = {0};
        uint64_t kind = SEND2(uint64_t, path, "elementAtIndex:associatedPoints:", uint64_t, i, CGPoint *, points);
        unsigned count = kind == 2 ? 3 : kind == 3 ? 0 : kind == 4 ? 2 : 1;
        ui_word(out, (uint32_t)kind);
        for (unsigned j = 0; j < count; ++j) {
            ui_word(out, float_word(points[j].x / size));
            ui_word(out, float_word(points[j].y / size));
        }
    }
}

// AppKit applies the current system font's optical tracking to its own
// advances. Store only nonzero additional pair adjustments for ASCII.
static void ui_spacing(FontWords *out, id font, double size, double *widths) {
    id attrs = SEND2(id, objc_getClass("NSMutableDictionary"), "dictionaryWithObject:forKey:",
                     id, font, id, NSFontAttributeName);
    SEND2(void, attrs, "setObject:forKey:", id, ui_number(0), id, NSLigatureAttributeName);
    for (unsigned a = 32; a <= 126; ++a) {
        if (widths[a] == 0) continue;
        void *pool = objc_autoreleasePoolPush();
        for (unsigned b = 32; b <= 126; ++b) {
            if (widths[b] == 0) continue;
            uint16_t chars[2] = {(uint16_t)a, (uint16_t)b};
            id pair = SEND2(id, objc_getClass("NSString"), "stringWithCharacters:length:",
                            const uint16_t *, chars, uint64_t, 2);
            double diff = SEND1(CGSize, pair, "sizeWithAttributes:", id, attrs).width - widths[a] - widths[b];
            if (diff > -0.001 && diff < 0.001) continue;
            ui_word(out, a);
            ui_word(out, b);
            ui_word(out, float_word(diff / size));
        }
        objc_autoreleasePoolPop(pool);
    }
}

// Output consists of ascent, descent, leading, glyph count, smoothing, then
// (scalar, advance, path commands) per character and finally kern triples.
// Values are in em units. An undersized caller retries with the returned
// word count. There is no retained native state or shared text storage.
uint32_t hdart_system_face(uint32_t weight, float size, const uint32_t *chars, uint64_t count,
                           uint32_t *words, uint64_t capacity) {
    if (!chars || !count || count > 1024 || weight < 1 || weight > 1000 ||
        !(size >= 6 && size <= 144) || (!words && capacity)) return 0;
    uint16_t units[2048];
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t cp = chars[i];
        if (cp < 32 || cp >= 0xfffe || (cp >= 0xd800 && cp <= 0xdfff)) return 0;
        units[2*i] = (uint16_t)cp;
        units[2*i+1] = ' ';  // no ligature can span requested glyphs
    }
    void *pool = objc_autoreleasePoolPush();
    id font = system_face(size, weight);
    if (!font) { objc_autoreleasePoolPop(pool); return 0; }
    id coverage = SEND0(id, font, "coveredCharacterSet");
    id sample = SEND2(id, objc_getClass("NSString"), "stringWithCharacters:length:",
                      const uint16_t *, units, uint64_t, count * 2);
    id storage = SEND2(id, SEND0(id, objc_getClass("NSTextStorage"), "alloc"), "initWithString:attributes:",
                       id, sample, id, ui_attribute(NSFontAttributeName, font));
    id layout = SEND0(id, objc_getClass("NSLayoutManager"), "new");
    SEND1(void, storage, "addLayoutManager:", id, layout);
    GlyphRange range = {0, 2 * count};
    SEND1(void, layout, "ensureGlyphsForCharacterRange:", GlyphRange, range);
    FontWords out = {words, 0, capacity};
    ui_word(&out, float_word(SEND0(double, font, "ascender") / size));
    ui_word(&out, float_word(SEND0(double, font, "descender") / size));
    ui_word(&out, float_word(SEND0(double, font, "leading") / size));
    ui_word(&out, 0);
    ui_word(&out, ui_font_smoothing());
    uint32_t copied = 0;
    double widths[128] = {0};
    uint64_t num_glyphs = SEND0(uint64_t, font, "numberOfGlyphs");
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t cp = chars[i];
        if (!SEND1(int8_t, coverage, "characterIsMember:", uint16_t, (uint16_t)cp)) continue;
        uint64_t at = SEND1(uint64_t, layout, "glyphIndexForCharacterAtIndex:", uint64_t, 2 * i);
        int8_t valid = 0;
        uint16_t glyph = SEND2(uint16_t, layout, "CGGlyphAtIndex:isValidIndex:", uint64_t, at, int8_t *, &valid);
        if (!valid || glyph == 0 || glyph >= num_glyphs) continue;
        double advance = SEND1(CGSize, font, "advancementForCGGlyph:", uint16_t, glyph).width;
        if (cp < 128) widths[cp] = advance;
        id path = SEND0(id, objc_getClass("NSBezierPath"), "bezierPath");
        CGPoint origin = {0, 0};
        SEND1(void, path, "moveToPoint:", CGPoint, origin);
        SEND2(void, path, "appendBezierPathWithCGGlyph:inFont:", uint16_t, glyph, id, font);
        ui_word(&out, cp);
        ui_word(&out, float_word(advance / size));
        ui_outline(&out, path, size);
        ++copied;
    }
    if (capacity > 3) words[3] = copied;
    ui_spacing(&out, font, size, widths);
    SEND1(void, storage, "removeLayoutManager:", id, layout);
    SEND0(void, layout, "release");
    SEND0(void, storage, "release");
    objc_autoreleasePoolPop(pool);
    return copied && out.count <= 2097152u ? (uint32_t)out.count : 0;
}
