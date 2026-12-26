#version 450
// Vulkan 1.3 fragment shader matching ui_core/scene.hirsel and ui_text/outline.hirsel.

// 0 = full alpha pass, 1 = specialized opaque pass, 2 = fast UI alpha pass (rect/glyph/segment).
layout(constant_id = 0) const uint PASS_MODE = 0u;

const uint KIND_RECT         = 0u;
const uint KIND_SHADOW       = 1u;
const uint KIND_GLYPH        = 2u;
const uint KIND_INSET_SHADOW = 3u;
const uint KIND_GRADIENT     = 4u;
const uint KIND_SEGMENT      = 5u;
const uint KIND_TRIANGLE     = 6u;
const uint KIND_IMAGE        = 7u;
const uint KIND_LAYER        = 8u;
const uint KIND_LAYER_END    = 9u;
const uint KIND_DASHED       = 10u;
const uint KIND_BACKDROP_BLUR = 11u;
const uint KIND_ARC          = 14u;

layout(push_constant) uniform Globals {
    vec2  viewport_size;
    float scale_factor;
    float depth_scale;
    uint  opaque_pass;
    uint  reverse_base;
} g;

struct Instance {
    vec4  rect;
    vec4  radii;
    vec4  fill;
    vec4  border;
    uvec4 params;
    vec4  uv;
    vec4  clip;
    uvec4 aux;
};

layout(std430, set = 0, binding = 0) readonly buffer Instances {
    Instance insts[];
};

layout(std430, set = 0, binding = 1) readonly buffer Outlines {
    uvec4 outlines[];
};

layout(std430, set = 0, binding = 2) readonly buffer Images {
    uint image_pixels[];
};

layout(location = 0) in vec2 v_local_pos;
layout(location = 1) flat in uint v_inst_id;
layout(location = 2) flat in vec4 v_fill;
layout(location = 3) in vec2 v_em_pos;
layout(location = 4) flat in uvec4 v_meta;
layout(location = 5) flat in vec4 v_geom;
layout(location = 6) flat in vec4 v_radii;
layout(location = 0) out vec4 out_color;

float rounded_box_sdf(vec2 p, vec2 half_sz, vec4 radii) {
    float raw_r = (p.x < 0.0) ? ((p.y < 0.0) ? radii.x : radii.w)
                              : ((p.y < 0.0) ? radii.y : radii.z);
    bool squircle = raw_r < 0.0;
    float r = min(abs(raw_r), min(half_sz.x, half_sz.y));
    vec2 q = abs(p) - half_sz + r;
    vec2 o = max(q, vec2(0.0));
    float outside = (squircle && r > 0.0)
        ? pow(o.x * o.x * o.x + o.y * o.y * o.y, 1.0 / 3.0)
        : length(o);
    float inside = min(max(q.x, q.y), 0.0);
    return outside + inside - r;
}

// Signed distance to a round-capped arc of radius `ra` around the origin, `hw` half thick,
// from `from` through `sweep` turns clockwise from 12 o'clock on a y-down screen.
float arc_sdf(vec2 lp, float ra, float from, float sweep, float hw) {
    if (sweep >= 1.0) return abs(length(lp) - ra) - hw;
    float mid = (from + sweep * 0.5) * 6.2831853;
    vec2 dir = vec2(sin(mid), -cos(mid));
    vec2 q = vec2(abs(dir.y * lp.x - dir.x * lp.y), dot(lp, dir));
    float ha = sweep * 3.14159265;
    vec2 sc = vec2(sin(ha), cos(ha));
    return ((sc.y * q.x > sc.x * q.y) ? length(q - sc * ra) : abs(length(q) - ra)) - hw;
}

float approx_erf(float x) {
    float s = sign(x);
    float ax = abs(x);
    float t = 1.0 / (1.0 + 0.3275911 * ax);
    float y = 1.0 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-ax * ax);
    return s * y;
}

// The blur (std dev sigma) of the box lo..hi at p, its corners rounded by radii. A square
// box has the exact separable erf integral. A rounded one uses Evan Wallace's approximation:
// the exact blur across x of each row of the rounded box, summed over four Gaussian-weighted
// rows in y. Mirrors box_shadow in ui_test/raster.hirsel.
float box_shadow(vec2 p, vec2 lo, vec2 hi, float sigma, vec4 radii) {
    float s = max(sigma, 0.5);
    float inv_s = 1.0 / (s * 1.41421356);
    vec2 half_sz = (hi - lo) * 0.5;
    vec2 q = p - (lo + half_sz);
    float raw_r = (q.x < 0.0) ? ((q.y < 0.0) ? radii.x : radii.w)
                              : ((q.y < 0.0) ? radii.y : radii.z);
    float corner = min(abs(raw_r), min(half_sz.x, half_sz.y));
    if (corner <= 0.0) {
        float gx = 0.5 * (approx_erf((hi.x - p.x) * inv_s) - approx_erf((lo.x - p.x) * inv_s));
        float gy = 0.5 * (approx_erf((hi.y - p.y) * inv_s) - approx_erf((lo.y - p.y) * inv_s));
        return clamp(gx * gy, 0.0, 1.0);
    }
    float y0 = clamp(-3.0 * s, q.y - half_sz.y, q.y + half_sz.y);
    float y1 = clamp(3.0 * s, q.y - half_sz.y, q.y + half_sz.y);
    float step_y = (y1 - y0) * 0.25;
    float norm = step_y / (s * 2.50662827);
    float y = y0 + step_y * 0.5;
    float sum = 0.0;
    for (int i = 0; i < 4; ++i) {
        float delta = min(half_sz.y - corner - abs(q.y - y), 0.0);
        float curved = half_sz.x - corner + sqrt(max(0.0, corner * corner - delta * delta));
        float across = 0.5 * (approx_erf((q.x + curved) * inv_s) - approx_erf((q.x - curved) * inv_s));
        sum += across * exp(-(y * y) / (2.0 * s * s)) * norm;
        y += step_y;
    }
    return clamp(sum, 0.0, 1.0);
}

float eval_windfoil_coverage(
    uint band_base,
    uint band_count,
    float y_min,
    float y_max,
    vec2 em_pt,
    float em_per_px,
    float inv_px
) {
    if (band_count == 0u || em_per_px <= 0.0) return 0.0;
    float y_span = y_max - y_min;
    if (y_span <= 1e-6) return 0.0;

    float sy0 = em_pt.y - 0.375 * em_per_px;
    float sy3 = em_pt.y + 0.375 * em_per_px;
    if (sy3 < y_min || sy0 > y_max) return 0.0;

    float inv_span = 1.0 / y_span;
    float bc_f = float(band_count);
    float half_px = 0.5 * em_per_px;
    float px_lo = em_pt.x - half_px;
    float px_hi = em_pt.x + half_px;

    // Fast path: all 4 subpixel scanlines lie inside the same horizontal band
    // (1 band header read and 1 curve read per curve instead of 4, plus convex-hull x culling).
    if (sy0 >= y_min && sy3 <= y_max) {
        uint b0 = min(uint(floor(clamp((sy0 - y_min) * inv_span, 0.0, 0.9999) * bc_f)), band_count - 1u);
        uint b3 = min(uint(floor(clamp((sy3 - y_min) * inv_span, 0.0, 0.9999) * bc_f)), band_count - 1u);
        if (b0 == b3) {
            float sy1 = em_pt.y - 0.125 * em_per_px;
            float sy2 = em_pt.y + 0.125 * em_per_px;
            uvec4 hdr = outlines[band_base + b0];
            uint curve_start = hdr.x;
            uint curve_count = hdr.y;
            vec4 w4 = vec4(0.0);
            for (uint ci = 0u; ci < curve_count; ++ci) {
                uvec4 t0 = outlines[curve_start + ci * 2u];
                uvec4 t1 = outlines[curve_start + ci * 2u + 1u];
                vec2 p0 = vec2(uintBitsToFloat(t0.x), uintBitsToFloat(t0.y));
                vec2 p2 = vec2(uintBitsToFloat(t1.x), uintBitsToFloat(t1.y));
                float y_lo = min(p0.y, p2.y);
                float y_hi = max(p0.y, p2.y);
                if (sy3 < y_lo || sy0 >= y_hi) continue;
                vec2 p1 = vec2(uintBitsToFloat(t0.z), uintBitsToFloat(t0.w));
                float x_hi = max(p0.x, max(p1.x, p2.x));
                if (x_hi <= px_lo) continue;
                float sign_w = (p0.y < p2.y) ? 1.0 : -1.0;
                float x_lo = min(p0.x, min(p1.x, p2.x));
                if (x_lo >= px_hi) {
                    if (sy0 >= y_lo && sy0 < y_hi) w4.x += sign_w;
                    if (sy1 >= y_lo && sy1 < y_hi) w4.y += sign_w;
                    if (sy2 >= y_lo && sy2 < y_hi) w4.z += sign_w;
                    if (sy3 >= y_lo && sy3 < y_hi) w4.w += sign_w;
                    continue;
                }
                float a = p0.y - 2.0 * p1.y + p2.y;
                float b = p1.y - p0.y;
                bool linear = abs(a) < 1e-6;
                if (linear && abs(b) < 1e-7) continue;
                float inv_2b = linear ? (1.0 / (2.0 * b)) : 0.0;
                float inv_a = linear ? 0.0 : (1.0 / a);
                float b2 = b * b;
                float sys[4] = float[4](sy0, sy1, sy2, sy3);
                for (int s = 0; s < 4; ++s) {
                    float sy = sys[s];
                    if (sy < y_lo || sy >= y_hi) continue;
                    float c = p0.y - sy;
                    float t;
                    if (linear) {
                        t = clamp(-c * inv_2b, 0.0, 1.0);
                    } else {
                        float sr = sqrt(max(b2 - a * c, 0.0));
                        float t1v = (-b + sr) * inv_a;
                        float t2v = (-b - sr) * inv_a;
                        t = (t1v >= -1e-4 && t1v <= 1.0001) ? clamp(t1v, 0.0, 1.0) : clamp(t2v, 0.0, 1.0);
                    }
                    float u = 1.0 - t;
                    float ix = u * u * p0.x + 2.0 * u * t * p1.x + t * t * p2.x;
                    float cov = clamp((ix - em_pt.x) * inv_px + 0.5, 0.0, 1.0);
                    w4[s] += sign_w * cov;
                }
            }
            vec4 c4 = clamp(abs(w4), vec4(0.0), vec4(1.0));
            return clamp((c4.x + c4.y + c4.z + c4.w) * 0.25, 0.0, 1.0);
        }
    }

    float total = 0.0;
    for (int s = 0; s < 4; ++s) {
        float sy = em_pt.y + ((float(s) + 0.5) * 0.25 - 0.5) * em_per_px;
        if (sy < y_min || sy > y_max) continue;
        float norm = clamp((sy - y_min) * inv_span, 0.0, 0.9999);
        uint b_idx = min(uint(floor(norm * bc_f)), band_count - 1u);
        uvec4 hdr = outlines[band_base + b_idx];
        uint curve_start = hdr.x;
        uint curve_count = hdr.y;

        float winding = 0.0;
        for (uint ci = 0u; ci < curve_count; ++ci) {
            uvec4 t0 = outlines[curve_start + ci * 2u];
            uvec4 t1 = outlines[curve_start + ci * 2u + 1u];
            vec2 p0 = vec2(uintBitsToFloat(t0.x), uintBitsToFloat(t0.y));
            vec2 p2 = vec2(uintBitsToFloat(t1.x), uintBitsToFloat(t1.y));
            float y_lo = min(p0.y, p2.y);
            float y_hi = max(p0.y, p2.y);
            if (sy < y_lo || sy >= y_hi) continue;
            vec2 p1 = vec2(uintBitsToFloat(t0.z), uintBitsToFloat(t0.w));
            float x_hi = max(p0.x, max(p1.x, p2.x));
            if (x_hi <= px_lo) continue;
            float sign_w = (p0.y < p2.y) ? 1.0 : -1.0;
            float x_lo = min(p0.x, min(p1.x, p2.x));
            if (x_lo >= px_hi) {
                winding += sign_w;
                continue;
            }
            float a = p0.y - 2.0 * p1.y + p2.y;
            float b = p1.y - p0.y;
            float c = p0.y - sy;
            float t = 0.0;
            if (abs(a) < 1e-6) {
                if (abs(b) < 1e-7) continue;
                t = clamp(-c / (2.0 * b), 0.0, 1.0);
            } else {
                float disc = max(b * b - a * c, 0.0);
                float sr = sqrt(disc);
                float t1v = (-b + sr) / a;
                float t2v = (-b - sr) / a;
                t = (t1v >= -1e-4 && t1v <= 1.0001) ? clamp(t1v, 0.0, 1.0) : clamp(t2v, 0.0, 1.0);
            }
            float u = 1.0 - t;
            float ix = u * u * p0.x + 2.0 * u * t * p1.x + t * t * p2.x;
            float cov = clamp((ix - em_pt.x) * inv_px + 0.5, 0.0, 1.0);
            winding += sign_w * cov;
        }
        total += clamp(abs(winding), 0.0, 1.0);
    }
    return clamp(total * 0.25, 0.0, 1.0);
}

vec4 unpack_rgba8(uint word) {
    return vec4(
        float(word & 0xFFu),
        float((word >> 8u) & 0xFFu),
        float((word >> 16u) & 0xFFu),
        float((word >> 24u) & 0xFFu)
    ) * (1.0 / 255.0);
}

vec4 sample_image_bilinear(uint base, uint w, uint h, vec2 uv) {
    if (w == 0u || h == 0u) return vec4(0.0);
    vec2 f = clamp(uv * vec2(float(w), float(h)) - 0.5, vec2(0.0), max(vec2(0.0), vec2(float(w) - 1.0, float(h) - 1.0)));
    uint x0 = min(uint(floor(f.x)), w - 1u);
    uint y0 = min(uint(floor(f.y)), h - 1u);
    uint x1 = min(x0 + 1u, w - 1u);
    uint y1 = min(y0 + 1u, h - 1u);
    vec2 t = fract(f);
    vec4 c00 = unpack_rgba8(image_pixels[base + y0 * w + x0]);
    vec4 c10 = unpack_rgba8(image_pixels[base + y0 * w + x1]);
    vec4 c01 = unpack_rgba8(image_pixels[base + y1 * w + x0]);
    vec4 c11 = unpack_rgba8(image_pixels[base + y1 * w + x1]);
    return mix(mix(c00, c10, t.x), mix(c01, c11, t.x), t.y);
}

// Coverage of a clip at p: 1 inside a square one, and the rounded-box SDF of its rect with the
// corner radii packed in its flags word (see ui_core/scene.hirsel) otherwise.
float clip_coverage(vec4 clip, uint flags, vec2 p) {
    vec4 radii = vec4(
        float((flags >> 4u) & 127u),
        float((flags >> 11u) & 127u),
        float((flags >> 18u) & 127u),
        float((flags >> 25u) & 127u)
    ) * 0.5;
    vec2 half_sz = (clip.zw - clip.xy) * 0.5;
    float d = rounded_box_sdf(p - clip.xy - half_sz, half_sz, radii);
    return clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
}

void main() {
    // Specialized opaque pass: clipped in vertex shader, zero SSBO reads, zero discard, full early-Z.
    if (PASS_MODE == 1u) {
        out_color = v_fill;
        return;
    }

    uint meta0 = v_meta.x;
    uint kind = meta0 & 255u;
    float cov = 1.0;
    if ((meta0 & 256u) != 0u) {
        uint id = v_inst_id;
        vec2 p = v_local_pos;
        uint space_w = v_meta.w;
        vec2 shift = (space_w != 0u) ? insts[space_w - 1u].rect.xy : vec2(0.0);
        uint flags = insts[id].aux.z;
        if ((flags & 0xFFFFFFF0u) != 0u) {
            cov = clip_coverage(insts[id].clip + shift.xyxy, flags, p);
        }
        if (space_w != 0u) {
            uint sp = space_w - 1u;
            uint sp_flags = insts[sp].aux.z;
            if ((sp_flags & 0xFFFFFFF0u) != 0u) {
                cov *= clip_coverage(insts[sp].clip, sp_flags, p);
            }
        }
    }
    if (PASS_MODE == 0u && g.opaque_pass != 0u) {
        out_color = v_fill;
        return;
    }

    vec4 color = vec4(0.0);

    if (kind == KIND_RECT) {
        float d = rounded_box_sdf(v_em_pos, v_geom.xy, v_radii);
        float c = clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
        float border_w = v_geom.z;
        if (border_w > 0.0) {
            vec4 border = insts[v_inst_id].border;
            if (border.a > 0.0) {
                float inner = clamp(0.5 - (d + border_w) * g.scale_factor, 0.0, 1.0);
                float ring = max(0.0, c - inner);
                color = v_fill * inner + border * ring;
            } else {
                color = v_fill * c;
            }
        } else {
            color = v_fill * c;
        }
    } else if (kind == KIND_GLYPH) {
        float gcov = eval_windfoil_coverage(
            v_meta.y, v_meta.z, v_geom.x, v_geom.y, v_em_pos, v_geom.z, v_geom.w
        );
        color = v_fill * gcov;
    } else if (kind == KIND_SEGMENT) {
        vec2 pa = v_em_pos;
        vec2 ba = v_geom.xy;
        float h = clamp(dot(pa, ba) * v_geom.z, 0.0, 1.0);
        float d = length(pa - ba * h) - v_geom.w;
        color = v_fill * clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
    } else if (PASS_MODE == 0u) {
        uint id = v_inst_id;
        vec2 p = v_local_pos;
        vec4 rect = v_geom;
        vec2 shift = v_radii.xy;
        vec2 half_sz = rect.zw * 0.5;
        vec2 center = rect.xy + half_sz;
        float border_w = uintBitsToFloat(v_meta.y);
        float sigma = uintBitsToFloat(v_meta.z);
        if (kind == KIND_GRADIENT) {
            float d = rounded_box_sdf(p - center, half_sz, insts[id].radii);
            float c = clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
            float t = clamp((p.y - rect.y) / max(rect.w, 1e-4), 0.0, 1.0);
            color = mix(v_fill, insts[id].border, t) * c;
        } else if (kind == KIND_SHADOW) {
            vec4 uv = insts[id].uv + shift.xyxy;
            color = v_fill * box_shadow(p, uv.xy, uv.zw, sigma, insts[id].radii);
        } else if (kind == KIND_INSET_SHADOW) {
            vec4 uv = insts[id].uv + shift.xyxy;
            float d = rounded_box_sdf(p - center, half_sz, insts[id].radii);
            float inside = clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
            color = v_fill * (inside * (1.0 - box_shadow(p, uv.xy, uv.zw, sigma, insts[id].radii)));
        } else if (kind == KIND_DASHED) {
            vec2 lp = p - center;
            float d = rounded_box_sdf(lp, half_sz, insts[id].radii);
            float outer = clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
            float inner = clamp(0.5 - (d + border_w) * g.scale_factor, 0.0, 1.0);
            float ring = max(0.0, outer - inner);
            float dist_h = abs(half_sz.y - abs(lp.y));
            float dist_v = abs(half_sz.x - abs(lp.x));
            float arc = (dist_h <= dist_v)
                ? ((lp.y < 0.0) ? (lp.x + half_sz.x) : ((half_sz.x - lp.x) + rect.z + rect.w))
                : ((lp.x >= 0.0) ? ((lp.y + half_sz.y) + rect.z) : ((half_sz.y - lp.y) + rect.z * 2.0 + rect.w));
            float dash = max(sigma, 1.0);
            float gap = max(insts[id].uv.x, 1.0);
            float period = dash + gap;
            float phase = arc - floor(arc / period) * period;
            float dash_cov = min(clamp(phase * g.scale_factor, 0.0, 1.0), clamp((dash - phase) * g.scale_factor, 0.0, 1.0));
            color = v_fill * (ring * dash_cov);
        } else if (kind == KIND_ARC) {
            vec4 uv = insts[id].uv;
            float d = arc_sdf(p - center, uv.x, uv.y, uv.z, border_w);
            color = v_fill * clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
        } else if (kind == KIND_TRIANGLE) {
            vec2 q = (p - rect.xy) / max(rect.zw, vec2(1e-5)) - vec2(0.5);
            vec4 radii = insts[id].radii;
            vec2 tip = radii.xy;
            vec2 dir = radii.zw;
            vec2 perp = vec2(-dir.y, dir.x);
            float d = max(
                max(dot(q - tip, -dir), (dot(q - tip, dir) - 0.5) * 0.70710678),
                abs(dot(q - tip, perp)) - max(0.0, 0.5 - dot(q - tip, dir)) * 0.85
            );
            vec2 uv = clamp((p - rect.xy) / max(rect.zw, vec2(1e-5)), vec2(0.0), vec2(1.0));
            float d2;
            if (dir.y > 0.5) {
                d2 = max(uv.y - 0.85, max(0.15 - uv.y, abs(uv.x - 0.5) - (0.85 - uv.y) * 0.65));
            } else if (dir.y < -0.5) {
                d2 = max(0.15 - uv.y, max(uv.y - 0.85, abs(uv.x - 0.5) - (uv.y - 0.15) * 0.65));
            } else if (dir.x > 0.5) {
                d2 = max(uv.x - 0.85, max(0.15 - uv.x, abs(uv.y - 0.5) - (0.85 - uv.x) * 0.65));
            } else {
                d2 = max(0.15 - uv.x, max(uv.x - 0.85, abs(uv.y - 0.5) - (uv.x - 0.15) * 0.65));
            }
            float edge = min(rect.z, rect.w) * d2;
            color = v_fill * clamp(0.5 - edge * g.scale_factor, 0.0, 1.0);
        } else if (kind == KIND_IMAGE) {
            vec4 uv = insts[id].uv;
            vec2 t = (p - rect.xy) / max(rect.zw, vec2(1e-5));
            vec2 sample_uv = mix(uv.xy, uv.zw, clamp(t, vec2(0.0), vec2(1.0)));
            uvec2 aux_xy = insts[id].aux.xy;
            uint iw = aux_xy.y & 0xFFFFu;
            uint ih = (aux_xy.y >> 16u) & 0xFFFFu;
            vec4 tex = sample_image_bilinear(aux_xy.x, iw, ih, sample_uv);
            float d = rounded_box_sdf(p - center, half_sz, insts[id].radii);
            float c = clamp(0.5 - d * g.scale_factor, 0.0, 1.0);
            color = tex * v_fill * c;
        }
    }

    out_color = color * cov;
}
