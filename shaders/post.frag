#version 450
// Multi-pass post-processing fragment shader for real GPU frosted-glass BackdropBlur
// and offscreen KIND_LAYER group-opacity compositing.

layout(set = 0, binding = 0) uniform texture2D src_tex;
layout(set = 0, binding = 1) uniform sampler src_samp;

layout(push_constant) uniform PostParams {
    vec4  rect;        // logical rect (x, y, w, h)
    vec4  radii;       // signed corner radii (negative = Apple continuous squircle)
    vec2  origin;      // device-pixel source origin
    float scale_factor;
    float sigma;       // layer opacity (mode 2)
    uint  mode;        // 0 horizontal, 1 vertical, 2 layer, 3 restore, 4 source copy
    uint  inset;
    uint  clip_flags;
    uint  radius;
    vec4  clip;
} p;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

float rounded_box_sdf(vec2 pt, vec2 half_sz, vec4 radii) {
    float raw_r = (pt.x < 0.0) ? ((pt.y < 0.0) ? radii.x : radii.w)
                               : ((pt.y < 0.0) ? radii.y : radii.z);
    bool squircle = raw_r < 0.0;
    float r = min(abs(raw_r), min(half_sz.x, half_sz.y));
    vec2 q = abs(pt) - half_sz + r;
    vec2 o = max(q, vec2(0.0));
    float outside = (squircle && r > 0.0)
        ? pow(o.x * o.x * o.x + o.y * o.y * o.y, 1.0 / 3.0)
        : length(o);
    float inside = min(max(q.x, q.y), 0.0);
    return outside + inside - r;
}

void main() {
    if (p.mode == 2u) {
        // Offscreen KIND_LAYER composite (src_tex holds premultiplied RGBA).
        vec4 layer = texture(sampler2D(src_tex, src_samp), v_uv);
        out_color = layer * clamp(p.sigma, 0.0, 1.0);
        return;
    }

    ivec2 pixel = ivec2(gl_FragCoord.xy);
    if (p.mode == 4u) {
        out_color = texelFetch(sampler2D(src_tex, src_samp), pixel + ivec2(p.origin), 0);
        return;
    }
    if (p.mode == 3u) {
        out_color = texelFetch(sampler2D(src_tex, src_samp), pixel - ivec2(p.origin), 0);
        return;
    }
    ivec2 last = textureSize(sampler2D(src_tex, src_samp), 0) - 1;
    bool horizontal = p.mode == 0u;
    ivec2 center = pixel + ivec2(horizontal ? int(p.inset) : -int(p.inset), 0);
    int r = int(p.radius);
    vec3 acc = vec3(0.0);
    for (int i = -r; i <= r; ++i) {
        ivec2 sample_at = center + (horizontal ? ivec2(i, 0) : ivec2(0, i));
        acc += texelFetch(sampler2D(src_tex, src_samp), clamp(sample_at, ivec2(0), last), 0).rgb;
    }
    vec3 blurred = acc / float(2 * r + 1);
    if (horizontal) {
        out_color = vec4(blurred, 1.0);
        return;
    }
    vec2 pos = (gl_FragCoord.xy + p.origin) / p.scale_factor;
    vec2 half_sz = p.rect.zw * 0.5;
    float d = rounded_box_sdf(pos - (p.rect.xy + half_sz), half_sz, p.radii);
    float cov = clamp(0.5 - d * max(p.scale_factor, 0.25), 0.0, 1.0);
    if (p.clip_flags != 0u) {
        vec4 radii = vec4((uvec4(p.clip_flags) >> uvec4(4,11,18,25)) & 127u) * 0.5;
        vec2 half_clip = (p.clip.zw - p.clip.xy) * 0.5;
        float dc = rounded_box_sdf(pos - p.clip.xy - half_clip, half_clip, radii);
        cov *= clamp(0.5 - dc * p.scale_factor, 0.0, 1.0);
    }
    out_color = cov <= 1e-4 ? vec4(0.0) : vec4(blurred * cov, cov);
}
