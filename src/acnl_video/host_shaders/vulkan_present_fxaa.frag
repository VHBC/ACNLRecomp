// Copyright 2026 ACNL recomp project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

// The present shader with FXAA (the compact FXAA of Timothy Lottes' NVIDIA paper, as widely used): edges are found by
// luma contrast with the four diagonal neighbours and blurred along their direction, in the source texture's pixels.

#version 450 core
#extension GL_ARB_separate_shader_objects : enable

layout (location = 0) in vec2 frag_tex_coord;
layout (location = 0) out vec4 color;

layout (push_constant, std140) uniform DrawInfo {
    mat4 modelview_matrix;
    vec4 i_resolution; // the source texture: width, height, 1 / width, 1 / height
    vec4 o_resolution;
    int screen_id_l;
    int screen_id_r;
    int layer;
    int reverse_interlaced;
};

layout (set = 0, binding = 0) uniform sampler2D screen_textures[3];

vec4 Sample(int screen_id, vec2 uv) {
#ifdef ARRAY_DYNAMIC_INDEX
    return texture(screen_textures[screen_id], uv);
#else
    switch (screen_id) {
    case 0:
        return texture(screen_textures[0], uv);
    case 1:
        return texture(screen_textures[1], uv);
    default:
        return texture(screen_textures[2], uv);
    }
#endif
}

const float REDUCE_MIN = 1.0 / 128.0;
const float REDUCE_MUL = 1.0 / 8.0;
const float SPAN_MAX = 8.0;
const vec3 LUMA = vec3(0.299, 0.587, 0.114);

void main() {
    const int id = screen_id_l;
    const vec2 uv = frag_tex_coord;
    const vec2 px = i_resolution.zw;
    const vec4 center = Sample(id, uv);
    const float l_nw = dot(Sample(id, uv + vec2(-1.0, -1.0) * px).rgb, LUMA);
    const float l_ne = dot(Sample(id, uv + vec2(1.0, -1.0) * px).rgb, LUMA);
    const float l_sw = dot(Sample(id, uv + vec2(-1.0, 1.0) * px).rgb, LUMA);
    const float l_se = dot(Sample(id, uv + vec2(1.0, 1.0) * px).rgb, LUMA);
    const float l_m = dot(center.rgb, LUMA);
    const float l_min = min(l_m, min(min(l_nw, l_ne), min(l_sw, l_se)));
    const float l_max = max(l_m, max(max(l_nw, l_ne), max(l_sw, l_se)));

    vec2 dir = vec2(-((l_nw + l_ne) - (l_sw + l_se)), (l_nw + l_sw) - (l_ne + l_se));
    const float reduce = max((l_nw + l_ne + l_sw + l_se) * 0.25 * REDUCE_MUL, REDUCE_MIN);
    const float scale = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * scale, vec2(-SPAN_MAX), vec2(SPAN_MAX)) * px;

    const vec3 a = 0.5 * (Sample(id, uv + dir * (1.0 / 3.0 - 0.5)).rgb + Sample(id, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    const vec3 b = a * 0.5 + 0.25 * (Sample(id, uv + dir * -0.5).rgb + Sample(id, uv + dir * 0.5).rgb);
    const float l_b = dot(b, LUMA);
    color = vec4((l_b < l_min || l_b > l_max) ? a : b, center.a);
}
