// WebGPU (WGSL) multi-pass post-processing shader for BackdropBlur and KIND_LAYER opacity.

struct PostParams {
    rect: vec4<f32>,
    radii: vec4<f32>,
    origin: vec2<u32>,
    scale_factor: f32,
    sigma: f32,
    mode: u32,
    radius: u32,
    clip_flags: u32,
    pad: u32,
    clip: vec4<f32>,
}

@group(0) @binding(0) var src_tex: texture_2d<f32>;
@group(0) @binding(1) var src_samp: sampler;
@group(0) @binding(2) var<uniform> p: PostParams;

struct VsOut {
    @builtin(position) pos: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs_main(@builtin(vertex_index) vid: u32) -> VsOut {
    let x = f32((vid << 1u) & 2u);
    let y = f32(vid & 2u);
    var out: VsOut;
    out.uv = vec2<f32>(x, y);
    out.pos = vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
    return out;
}

fn rounded_box_sdf(pt: vec2<f32>, half_sz: vec2<f32>, radii: vec4<f32>) -> f32 {
    var raw_r: f32;
    if (pt.x < 0.0) {
        if (pt.y < 0.0) { raw_r = radii.x; } else { raw_r = radii.w; }
    } else {
        if (pt.y < 0.0) { raw_r = radii.y; } else { raw_r = radii.z; }
    }
    let squircle = raw_r < 0.0;
    let r = min(abs(raw_r), min(half_sz.x, half_sz.y));
    let q = abs(pt) - half_sz + r;
    let o = max(q, vec2<f32>(0.0));
    var outside: f32;
    if (squircle && r > 0.0) {
        outside = pow(o.x * o.x * o.x + o.y * o.y * o.y, 1.0 / 3.0);
    } else {
        outside = length(o);
    }
    let inside = min(max(q.x, q.y), 0.0);
    return outside + inside - r;
}

@fragment
fn fs_main(in: VsOut) -> @location(0) vec4<f32> {
    if (p.mode == 2u) {
        let layer = textureSampleLevel(src_tex, src_samp, in.uv, 0.0);
        return layer * clamp(p.sigma, 0.0, 1.0);
    }

    let horizontal = p.mode == 0u;
    let pixel = vec2<i32>(in.pos.xy);
    let origin = vec2<i32>(p.origin);
    let center = select(pixel - origin, pixel + origin, horizontal);
    let last = vec2<i32>(textureDimensions(src_tex, 0)) - vec2<i32>(1);
    var cov = 1.0;
    if (!horizontal) {
        let pos = in.pos.xy / p.scale_factor;
        let half_sz = p.rect.zw * 0.5;
        let d = rounded_box_sdf(pos - (p.rect.xy + half_sz), half_sz, p.radii);
        cov = clamp(0.5 - d * max(p.scale_factor, 0.25), 0.0, 1.0);
        if (p.clip_flags != 0u) {
            let radii = vec4<f32>((vec4<u32>(p.clip_flags) >> vec4<u32>(4,11,18,25)) & vec4<u32>(127)) * 0.5;
            let h = (p.clip.zw - p.clip.xy) * 0.5;
            let dc = rounded_box_sdf(pos - p.clip.xy - h, h, radii);
            cov *= clamp(0.5 - dc * p.scale_factor, 0.0, 1.0);
        }
        if (cov <= 1e-4) { discard; }
    }
    let r = i32(p.radius);
    var acc = vec3<f32>(0.0);
    for (var i = -r; i <= r; i++) {
        let tap = center + select(vec2<i32>(0, i), vec2<i32>(i, 0), horizontal);
        acc += textureLoad(src_tex, clamp(tap, vec2<i32>(0), last), 0).rgb;
    }
    return vec4<f32>(acc / f32(2 * r + 1) * cov, cov);
}
