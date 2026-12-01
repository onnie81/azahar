// Copyright © 2026 Danele Murua
// SPDX-License-Identifier: MIT

#version 450 core

layout(binding = 0) uniform sampler2D depth_source;

void main() {
    gl_FragDepth = texelFetch(depth_source, ivec2(gl_FragCoord.xy), 0).r;
}
