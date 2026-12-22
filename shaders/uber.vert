#version 450
// Vulkan 1.3 vertex shader matching ui_core/scene.hirsel (128 B Instance, 32 x u32).
// Compiled offline to SPIR-V (`glslangValidator -V`).

layout(push_constant) uniform Globals {
    vec2  viewport_size;
    float scale_factor;
    float depth_scale;
    uint  opaque_pass;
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

// How far off a device pixel, in pixels, an edge still counts as on it: rounding, and less than
// an 8-bit colour can show.
const float EDGE_SLACK = 1.0 / 512.0;

// A solid fill whose edges, already placed, are on device pixels has no pixel it only partly
// covers. Any other one is blended.
bool opaque_quad(Instance inst) {
    if ((inst.aux.z & 1u) == 0u) return false;
    vec4 edges = vec4(inst.rect.xy, inst.rect.xy + inst.rect.zw) * g.scale_factor;
    return all(lessThan(abs(edges - round(edges)), vec4(EDGE_SLACK)));
}

void main() {
    uint iid = uint(gl_InstanceIndex);
    Instance inst = insts[iid];
    if (inst.params.w != 0u) inst.rect.xy += insts[inst.params.w - 1u].rect.xy;
    if ((g.opaque_pass != 0u) != opaque_quad(inst)) {
        gl_Position = vec4(-2.0, -2.0, 0.0, 1.0);
        v_local_pos = vec2(0.0);
        v_inst_id = iid;
        return;
    }
    vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    // Every pixel the rect touches is shaded, for the fragment to say how much of it is covered.
    vec2 pixels = (inst.rect.xy + corner * inst.rect.zw) * g.scale_factor;
    vec2 pos = mix(floor(pixels + EDGE_SLACK), ceil(pixels - EDGE_SLACK), corner) / g.scale_factor;
    // Vulkan NDC: y increases downward, z in [0, 1]. Strict painter's-order depth via iid.
    vec2 ndc = (pos / g.viewport_size) * 2.0 - 1.0;
    float z = 1.0 - float(iid + 1u) * g.depth_scale;
    gl_Position = vec4(ndc, z, 1.0);
    v_local_pos = pos;
    v_inst_id = iid;
}
