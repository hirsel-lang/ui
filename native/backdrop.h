#pragma once

// Top-left device pixels. Horizontal output is [x, x+w) × [sy, sy+sh).
// Integer taps need no bilinear guard texel. Only the true target can cut a tap.
typedef struct {
    uint32_t x, y, w, h, sx, sy, sw, sh, radius;
} BlurBox;

typedef struct {
    BlurBox box;
    uint32_t *words;
    size_t count, capacity, valid_words;
    int valid, hit;
} Backdrop;

typedef struct {
    const uint32_t *outlines, *images;
    uint64_t outline_count, image_count;
    int live_images;
} BlurResources;

static float blur_float(uint32_t bits) {
    float x;
    memcpy(&x, &bits, sizeof(x));
    return x;
}

static uint32_t blur_edge(float v, uint32_t limit, int ceil) {
    if (!(v > 0)) return 0;
    if (v >= (float)limit) return limit;
    uint32_t n = (uint32_t)v;
    return n + (ceil && (float)n < v);
}

static BlurBox blur_box(const uint32_t *w, float scale, uint32_t width, uint32_t height) {
    float filter = scale > 0.25f ? scale : 0.25f;
    float fringe = 0.5f * scale / filter;
    float x = blur_float(w[0]), y = blur_float(w[1]);
    float l = x * scale - fringe, t = y * scale - fringe;
    float r = (x + blur_float(w[2])) * scale + fringe;
    float b = (y + blur_float(w[3])) * scale + fringe;
    if (l < blur_float(w[24]) * scale) l = blur_float(w[24]) * scale;
    if (t < blur_float(w[25]) * scale) t = blur_float(w[25]) * scale;
    if (r > blur_float(w[26]) * scale) r = blur_float(w[26]) * scale;
    if (b > blur_float(w[27]) * scale) b = blur_float(w[27]) * scale;
    uint32_t x0 = blur_edge(l - 0.5f, width, 1), y0 = blur_edge(t - 0.5f, height, 1);
    uint32_t x1 = r < 0.5f ? 0u : blur_edge(r - 0.5f, width - 1, 0) + 1;
    uint32_t y1 = b < 0.5f ? 0u : blur_edge(b - 0.5f, height - 1, 0) + 1;
    if (x1 <= x0 || y1 <= y0) return (BlurBox){0};
    uint32_t radius = blur_edge(blur_float(w[18]) * filter + 0.5f, 16, 0);
    if (!radius) radius = 1;
    uint32_t sx = x0 > radius ? x0 - radius : 0, sy = y0 > radius ? y0 - radius : 0;
    uint32_t end_x = x1 + radius < width ? x1 + radius : width;
    uint32_t end_y = y1 + radius < height ? y1 + radius : height;
    return (BlurBox){x0, y0, x1 - x0, y1 - y0, sx, sy, end_x - sx, end_y - sy, radius};
}

static int blur_meets(BlurBox b, float x, float y, float right, float bottom) {
    return x < b.sx + b.sw && right > b.sx && y < b.sy + b.sh && bottom > b.sy;
}

// Compare exact words in painter order while replacing the previous snapshot.
static int blur_words(Backdrop *p, const uint32_t *src, size_t count) {
    if (count > SIZE_MAX / 4 - p->count) return 0;
    size_t end = p->count + count;
    if (end > p->capacity) {
        size_t cap = end < SIZE_MAX / 8 ? end * 2 : end;
        uint32_t *buf = realloc(p->words, cap * sizeof(uint32_t));
        if (!buf) return 0;
        p->words = buf;
        p->capacity = cap;
    }
    if (!count) return 1;
    uint32_t *dst = p->words + p->count;
    if (!p->hit || end > p->valid_words || memcmp(dst, src, count * 4)) {
        p->hit = 0;
        memcpy(dst, src, count * 4);
    }
    p->count = end;
    return 1;
}

static int blur_resource(Backdrop *p, const uint32_t *w, BlurResources res) {
    uint64_t base = w[28], size = w[29];
    if (w[17] == 7u) {
        uint64_t n = (size & 65535) * (size >> 16);
        return !res.live_images && base + n <= res.image_count && res.images &&
            blur_words(p, res.images + base, n);
    }
    if (w[17] != 2u && w[17] != 13u) return 1;
    if ((base + size) * 4 > res.outline_count || !res.outlines ||
        !blur_words(p, res.outlines + base * 4, size * 4)) return 0;
    for (uint64_t i = base; i < base + size; ++i) {
        uint64_t at = (uint64_t)res.outlines[i * 4] * 4;
        uint64_t n = (uint64_t)res.outlines[i * 4 + 1] * 8;
        if (at + n > res.outline_count || !blur_words(p, res.outlines + at, n)) return 0;
    }
    return 1;
}

static void backdrop_update(Backdrop *panels, size_t index, const uint32_t *stream,
    uint64_t start, uint64_t stop, uint32_t width, uint32_t height, float scale,
    float vw, float vh, uint32_t bg, BlurResources res)
{
    Backdrop *p = panels + index;
    BlurBox b = p->box;
    p->hit = p->valid;
    p->valid = 0;
    p->valid_words = p->count;
    p->count = 0;
    if (!b.w) { p->hit = 0; return; }
    uint32_t globals[] = {width, height, start ? 0 : bg, 0, 0, 0};
    memcpy(globals + 3, &scale, 4);
    memcpy(globals + 4, &vw, 4);
    memcpy(globals + 5, &vh, 4);
    if (!blur_words(p, globals, 6) || !blur_words(p, stream + stop * 32, 32)) goto miss;
    size_t earlier = 0;
    for (uint64_t i = 0; i < stop; ++i) {
        const uint32_t *w = stream + i * 32;
        uint32_t k = w[17];
        if (k == KIND_BACKDROP_BLUR) {
            Backdrop *prior = panels + earlier++;
            BlurBox a = prior->box;
            if (i >= start && a.w && blur_meets(b, a.x, a.y, a.x + a.w, a.y + a.h)) {
                if (!prior->hit) p->hit = 0;
                uint32_t marker[] = {k, (uint32_t)earlier, (uint32_t)((uint64_t)earlier >> 32)};
                if (!blur_words(p, marker, 3)) goto miss;
            }
            continue;
        }
        if (i < start || k == 15u || k == 13u) continue;
        const uint32_t *space = NULL;
        if (k != KIND_LAYER && k != KIND_LAYER_END) {
            float x = blur_float(w[0]), y = blur_float(w[1]);
            if (w[19]) {
                if (w[19] > i) goto miss;
                space = stream + (uint64_t)(w[19] - 1) * 32;
                x += blur_float(space[0]);
                y += blur_float(space[1]);
            }
            if (!blur_meets(b, x * scale, y * scale, (x + blur_float(w[2])) * scale,
                (y + blur_float(w[3])) * scale)) continue;
        }
        if (!blur_words(p, &k, 1) || !blur_words(p, w, 32) ||
            (space && !blur_words(p, space, 32)) || !blur_resource(p, w, res)) goto miss;
        if (k == 12u) {
            uint64_t waves = w[31] & 255, digits = w[31] >> 8;
            uint64_t end = i + 1 + waves + digits;
            if (end > stop || !blur_words(p, w + 32, (waves + digits) * 32)) goto miss;
            for (uint64_t j = end - digits; j < end; ++j) {
                if (!blur_resource(p, stream + j * 32, res)) goto miss;
            }
        }
    }
    p->hit = p->hit && p->count == p->valid_words;
    p->valid = 1;
    return;
miss:
    p->hit = 0;
}

static void free_backdrops(Backdrop *panels, uint64_t count) {
    for (uint64_t i = 0; i < count; ++i) free(panels[i].words);
    free(panels);
}

static uint32_t post_counts(const uint32_t *words, uint64_t count, uint64_t *blurs) {
    uint32_t depth = 0, peak = 0;
    *blurs = 0;
    for (uint64_t i = 0; i < count; ++i) {
        uint32_t kind = words[i * 32u + 17u];
        if (kind == KIND_LAYER && depth < MAX_LAYER_DEPTH) ++depth;
        if (kind == KIND_LAYER_END && depth) --depth;
        if (kind == KIND_BACKDROP_BLUR) ++*blurs;
        if (depth > peak) peak = depth;
    }
    return peak;
}
