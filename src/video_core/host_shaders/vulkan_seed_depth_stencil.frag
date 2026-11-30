// Copyright © 2026 Danele Murua
// SPDX-License-Identifier: MIT

#version 450 core
#extension GL_ARB_shader_stencil_export : require

layout(binding = 0) uniform sampler2D depth_source;
layout(binding = 1) uniform usampler2D stencil_source;

void main() {
    const ivec2 texel = ivec2(gl_FragCoord.xy);
    gl_FragDepth = texelFetch(depth_source, texel, 0).r;
    gl_FragStencilRefARB = int(texelFetch(stencil_source, texel, 0).r);
}
