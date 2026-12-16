// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <bitset>
#include "common/common_types.h"
#include "video_core/shader/generator/glsl_shader_decompiler.h"

namespace Pica {
struct ShaderSetup;
}

namespace Pica::Shader::Generator {

/**
 * Whether the vertex data and float uniforms a draw's program reads are within
 * GLSL::BoundedInputMagnitude, for picking the program with its bounded multiplies unsanitized.
 * The renderer reports the vertex array as it copies it.
 */
class InputBounds {
public:
    /// Starts the vertex array of a draw
    void BeginVertexArray();

    /**
     * Measures a loader's float attributes in its copied vertices.
     * @param float_words the 4-byte words of a vertex that hold float attributes
     * @param float_regs the input registers those attributes go to
     */
    void AddLoader(const u8* data, u32 stride, u32 count, u64 float_words, u16 float_regs);

    /// A loader whose float attributes aren't measured, so count as unbounded
    void AddUnmeasured(u64 float_words, u16 float_regs);

    /// Measures the fixed value of an input register
    void AddFixed(u32 reg, const std::array<float, 4>& value);

    /// Forgets the magnitudes of the float uniforms, which have changed
    void InvalidateUniforms();

    bool Check(const GLSL::BoundedReads& reads, const Pica::ShaderSetup& setup);

private:
    struct FloatMask {
        u64 words = 0;
        u32 vertex_words = 0;
        u32 block_words = 0;
        std::array<u32, 256> bits{};
    };

    struct Loader {
        u16 regs;
        u32 largest; ///< The largest magnitude as float bits
    };

    std::array<FloatMask, 12> masks{};
    std::array<Loader, 12> loaders{};
    u32 loader_count = 0;
    u16 unbounded_regs = 0;
    std::bitset<96> unbounded_uniforms;
    bool uniforms_valid = false;
};

} // namespace Pica::Shader::Generator
