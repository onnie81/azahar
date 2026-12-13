// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <unordered_map>
#include "common/common_types.h"

namespace Pica {
struct ShaderSetup;
}

namespace Pica::Shader {

/// Whether each vertex's outputs depend only on its inputs and the uniforms, and never on the
/// registers the previous vertex left in the shader unit. Such a vertex shader can run its vertices
/// on several units at once and give what one unit gives.
bool IsUnitStateFree(const ShaderSetup& setup, u32 entry_point, u32 output_mask);

/// The same, remembered per program, swizzles, entry point, output mask and flow uniforms.
class UnitStateCache {
public:
    bool IsUnitStateFree(ShaderSetup& setup, u32 entry_point, u32 output_mask);

private:
    std::unordered_map<u64, bool> results;
};

} // namespace Pica::Shader
