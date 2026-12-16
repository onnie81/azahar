// Copyright 2017 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#pragma once

#include <bitset>
#include <functional>
#include <optional>
#include <string>
#include "video_core/pica/shader_setup.h"

namespace Pica::Shader::Generator::GLSL {

using RegGetter = std::function<std::string(u32)>;

/// The magnitude the inputs and the float uniforms stay within for a draw that runs a program with
/// its bounded multiplies left unsanitized
constexpr float BoundedInputMagnitude = 65536.0f;

/**
 * @param bounded_inputs the inputs and the float uniforms are within BoundedInputMagnitude, so
 * multiplies whose factors can't be infinite or NaN go unsanitized
 */
std::string DecompileProgram(const Pica::ProgramCode& program_code,
                             const Pica::SwizzleData& swizzle_data, u32 main_offset,
                             const RegGetter& inputreg_getter, const RegGetter& outputreg_getter,
                             bool sanitize_mul, u32 folded_bools = 0, bool bounded_inputs = false);

struct BoundedReads {
    std::bitset<96> uniforms; ///< The float uniforms the program reads
    u16 inputs;               ///< The input registers the program reads
};

/// What has to be bounded for multiplies of the program to go unsanitized, none when none can
std::optional<BoundedReads> GetBoundedReads(const Pica::ProgramCode& program_code,
                                            const Pica::SwizzleData& swizzle_data,
                                            u32 main_offset, u32 folded_bools);

} // namespace Pica::Shader::Generator::GLSL
