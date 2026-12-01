// Copyright © 2026 Danele Murua
// SPDX-License-Identifier: MIT

#version 450 core

layout(binding = 1) uniform usampler2D stencil_source;

layout(push_constant) uniform PushConstants {
    vec2 bit;
    vec2 unused;
};

void main() {
    if (((texelFetch(stencil_source, ivec2(gl_FragCoord.xy), 0).r >> uint(bit.x)) & 1u) == 0u) {
        discard;
    }
}
