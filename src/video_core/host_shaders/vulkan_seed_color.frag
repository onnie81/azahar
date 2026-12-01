// Copyright © 2026 Danele Murua
// SPDX-License-Identifier: MIT

#version 450 core

layout(binding = 0) uniform sampler2D source;

layout(location = 0) out vec4 color;

void main() {
    color = texelFetch(source, ivec2(gl_FragCoord.xy), 0);
}
