// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include "video_core/pica/shader_setup.h"
#include "video_core/shader/generator/input_bounds.h"

namespace Pica::Shader::Generator {

namespace {

constexpr u32 Limit = std::bit_cast<u32>(GLSL::BoundedInputMagnitude);

/// The largest magnitude, as float bits, of the words the mask selects, the mask repeating every
/// block_words words
u32 LargestMagnitude(const u8* data, u32 words, const u32* mask, u32 block_words) {
    u32 largest = 0;
    for (u32 start = 0; start < words; start += block_words) {
        const u32 size = std::min(block_words, words - start);
        const u8* block = data + start * 4;
        for (u32 i = 0; i < size; ++i) {
            u32 bits;
            std::memcpy(&bits, block + i * 4, sizeof(bits));
            largest = std::max(largest, bits & mask[i]);
        }
    }
    return largest;
}

} // Anonymous namespace

void InputBounds::BeginVertexArray() {
    loader_count = 0;
    unbounded_regs = 0;
}

void InputBounds::AddLoader(const u8* data, u32 stride, u32 count, u64 float_words,
                            u16 float_regs) {
    if (float_words == 0) {
        return;
    }
    if (loader_count == loaders.size()) {
        unbounded_regs = 0xFFFF;
        return;
    }
    Loader& loader = loaders[loader_count];
    loader.regs = float_regs;
    loader.largest = std::numeric_limits<u32>::max();

    const u32 vertex_words = stride / 4;
    if (stride % 4 == 0 && vertex_words != 0 && vertex_words < 64 &&
        (float_words >> vertex_words) == 0) {
        FloatMask& mask = masks[loader_count];
        if (mask.words != float_words || mask.vertex_words != vertex_words) {
            mask.words = float_words;
            mask.vertex_words = vertex_words;
            mask.block_words = static_cast<u32>(mask.bits.size()) / vertex_words * vertex_words;
            for (u32 i = 0; i < vertex_words; ++i) {
                mask.bits[i] = ((float_words >> i) & 1) != 0 ? 0x7FFFFFFF : 0;
            }
            for (u32 i = vertex_words; i < mask.block_words; ++i) {
                mask.bits[i] = mask.bits[i - vertex_words];
            }
        }
        loader.largest =
            LargestMagnitude(data, vertex_words * count, mask.bits.data(), mask.block_words);
    }
    ++loader_count;
}

void InputBounds::AddUnmeasured(u64 float_words, u16 float_regs) {
    if (float_words != 0) {
        unbounded_regs |= float_regs;
    }
}

void InputBounds::AddFixed(u32 reg, const std::array<float, 4>& value) {
    for (const float component : value) {
        if (!(std::abs(component) <= GLSL::BoundedInputMagnitude)) {
            unbounded_regs |= static_cast<u16>(1u << reg);
        }
    }
}

void InputBounds::InvalidateUniforms() {
    uniforms_valid = false;
}

bool InputBounds::Check(const GLSL::BoundedReads& reads, const Pica::ShaderSetup& setup) {
    if (!uniforms_valid) {
        for (std::size_t j = 0; j < unbounded_uniforms.size(); ++j) {
            const auto& value = setup.uniforms.f[j];
            u32 largest = 0;
            for (std::size_t i = 0; i < 4; ++i) {
                largest = std::max(largest, std::bit_cast<u32>(value[i].ToFloat32()) & 0x7FFFFFFF);
            }
            unbounded_uniforms[j] = largest > Limit;
        }
        uniforms_valid = true;
    }
    if ((reads.uniforms & unbounded_uniforms).any()) {
        return false;
    }
    if ((unbounded_regs & reads.inputs) != 0) {
        return false;
    }
    for (u32 i = 0; i < loader_count; ++i) {
        if ((loaders[i].regs & reads.inputs) != 0 && loaders[i].largest > Limit) {
            return false;
        }
    }
    return true;
}

} // namespace Pica::Shader::Generator
