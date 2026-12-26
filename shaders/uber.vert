#version 450
// Vulkan 1.3 vertex shader matching ui_core/scene.hirsel (128 B Instance, 32 x u32).
// Compiled offline to SPIR-V (`glslc --target-env=vulkan1.3 -O`).

// 0 = full alpha pass (or legacy dynamic opaque_pass), 1 = specialized opaque pass, 2 = fast UI alpha pass.
layout(constant_id = 0) const uint PASS_MODE = 0u;

const uint KIND_RECT       = 0u;
const uint KIND_GLYPH      = 2u;
const uint KIND_SEGMENT    = 5u;
const uint KIND_LAYER      = 8u;
const uint KIND_LAYER_END  = 9u;
const uint KIND_FIELD_DATA = 13u;
const uint KIND_SPACE      = 15u;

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

layout(location = 0) out vec2 v_local_pos;
layout(location = 1) flat out uint v_inst_id;
layout(location = 2) flat out vec4 v_fill;
layout(location = 3) out vec2 v_em_pos;
layout(location = 4) flat out uvec4 v_meta;
layout(location = 5) flat out vec4 v_geom;
layout(location = 6) flat out vec4 v_radii;

// How far off a device pixel, in pixels, an edge still counts as on it: rounding, and less than
// an 8-bit colour can show.
const float EDGE_SLACK = 1.0 / 512.0;

// A solid fill whose edges, already placed, are on device pixels and whose clip is square has no
// pixel it only partly covers. Any other one is blended.
bool opaque_quad(vec4 rect, uint flags, uint sp_flags) {
    if ((flags & 1u) == 0u) return false;
    if ((flags & 0xFFFFFFF0u) != 0u || (sp_flags & 0xFFFFFFF0u) != 0u) return false;
    vec4 edges = vec4(rect.xy, rect.xy + rect.zw) * g.scale_factor;
    return all(lessThan(abs(edges - round(edges)), vec4(EDGE_SLACK)));
}

void emit_culled(uint iid) {
    gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
    v_local_pos = vec2(0.0);
    v_inst_id = iid;
    v_fill = vec4(0.0);
    v_em_pos = vec2(0.0);
    v_meta = uvec4(0u);
    v_geom = vec4(0.0);
    v_radii = vec4(0.0);
}

void main() {
    // Opaque pass draws front-to-back so hardware early-Z + HiZ rejects occluded backgrounds.
    uint iid = (PASS_MODE == 1u) ? (g.reverse_base - uint(gl_InstanceIndex)) : uint(gl_InstanceIndex);
    uvec4 params = insts[iid].params;
    uint kind = params.y;
    if (kind == KIND_SPACE || kind == KIND_FIELD_DATA || kind == KIND_LAYER || kind == KIND_LAYER_END) {
        emit_culled(iid);
        return;
    }

    vec4 rect = insts[iid].rect;
    vec4 clip = insts[iid].clip;
    uint flags = insts[iid].aux.z;
    uint sp_flags = 0u;
    vec2 shift = vec2(0.0);
    if (params.w != 0u) {
        uint sp = params.w - 1u;
        shift = insts[sp].rect.xy;
        rect.xy += shift;
        clip += shift.xyxy;
        vec4 sp_clip = insts[sp].clip;
        clip = vec4(max(clip.xy, sp_clip.xy), min(clip.zw, sp_clip.zw));
        sp_flags = insts[sp].aux.z;
    }

    bool is_opaque = opaque_quad(rect, flags, sp_flags);
    bool want_opaque = (PASS_MODE == 1u) || (PASS_MODE == 0u && g.opaque_pass != 0u);
    if (want_opaque != is_opaque) {
        emit_culled(iid);
        return;
    }

    // Clip every quad to exact covered pixel centers in the vertex shader:
    // pixel px has center px + 0.5, so clip_lo <= px + 0.5 <= clip_hi <=> ceil(clip_lo - 0.5) .. floor(clip_hi - 0.5) + 1.
    vec2 c_lo = ceil(clip.xy * g.scale_factor - 0.5);
    vec2 c_hi = floor(clip.zw * g.scale_factor - 0.5) + 1.0;
    vec2 r_lo = is_opaque ? round(rect.xy * g.scale_factor)
                          : floor(rect.xy * g.scale_factor + EDGE_SLACK);
    vec2 r_hi = is_opaque ? round((rect.xy + rect.zw) * g.scale_factor)
                          : ceil((rect.xy + rect.zw) * g.scale_factor - EDGE_SLACK);
    vec2 px_lo = max(r_lo, c_lo);
    vec2 px_hi = min(r_hi, c_hi);
    if (px_lo.x >= px_hi.x || px_lo.y >= px_hi.y) {
        emit_culled(iid);
        return;
    }

    vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    vec2 pos = mix(px_lo, px_hi, corner) / g.scale_factor;
    // Vulkan NDC: y increases downward, z in [0, 1]. Strict painter's-order depth via iid.
    vec2 ndc = (pos / g.viewport_size) * 2.0 - 1.0;
    float z = 1.0 - float(iid + 1u) * g.depth_scale;
    gl_Position = vec4(ndc, z, 1.0);
    v_local_pos = pos;
    v_inst_id = iid;
    v_fill = insts[iid].fill;

    if (PASS_MODE == 1u) {
        v_em_pos = vec2(0.0);
        v_meta = uvec4(0u);
        v_geom = vec4(0.0);
        v_radii = vec4(0.0);
        return;
    }

    uint has_rc = (((flags & 0xFFFFFFF0u) != 0u) || ((sp_flags & 0xFFFFFFF0u) != 0u)) ? 256u : 0u;
    if (kind == KIND_RECT) {
        vec2 half_sz = rect.zw * 0.5;
        vec2 center = rect.xy + half_sz;
        v_em_pos = pos - center;
        v_meta = uvec4(kind | has_rc, params.x, 0u, params.w);
        v_geom = vec4(half_sz, uintBitsToFloat(params.x), 0.0);
        v_radii = insts[iid].radii;
    } else if (kind == KIND_GLYPH) {
        vec4 uv = insts[iid].uv;
        vec2 t = (pos - rect.xy) / max(rect.zw, vec2(1e-5));
        v_em_pos = vec2(mix(uv.x, uv.z, t.x), mix(uv.w, uv.y, t.y));
        uvec2 aux_xy = insts[iid].aux.xy;
        vec2 y_bounds = insts[iid].border.xy;
        float em_per_px = uintBitsToFloat(params.z) / max(g.scale_factor, 0.25);
        v_meta = uvec4(kind | has_rc, aux_xy.x, aux_xy.y, params.w);
        v_geom = vec4(y_bounds.x, y_bounds.y, em_per_px, 1.0 / max(em_per_px, 1e-9));
        v_radii = vec4(0.0);
    } else if (kind == KIND_SEGMENT) {
        vec4 uv = insts[iid].uv + shift.xyxy;
        vec2 ba = uv.zw - uv.xy;
        v_em_pos = pos - uv.xy;
        v_meta = uvec4(kind | has_rc, 0u, 0u, params.w);
        v_geom = vec4(ba.x, ba.y, 1.0 / max(dot(ba, ba), 1e-6), uintBitsToFloat(params.x));
        v_radii = vec4(0.0);
    } else {
        v_em_pos = pos;
        v_meta = uvec4(kind | has_rc, params.x, params.z, params.w);
        v_geom = rect;
        v_radii = vec4(shift, 0.0, 0.0);
    }
}
