// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <map>
#include <vector>
#include <nihstro/shader_bytecode.h>
#include "common/hash.h"
#include "video_core/pica/shader_setup.h"
#include "video_core/shader/unit_state_analysis.h"

using nihstro::Instruction;
using nihstro::OpCode;
using nihstro::RegisterType;
using nihstro::SourceRegister;
using nihstro::SwizzlePattern;

namespace Pica::Shader {

namespace {

// Registers written on every path so far (must), or on some path of the program (may).
struct Written {
    u64 temporary = 0;
    u64 output = 0;
    u8 address = 0;
    u8 cond = 0;

    void Intersect(const Written& other) {
        temporary &= other.temporary;
        output &= other.output;
        address &= other.address;
        cond &= other.cond;
    }
    void Unite(const Written& other) {
        temporary |= other.temporary;
        output |= other.output;
        address |= other.address;
        cond |= other.cond;
    }
    bool operator==(const Written&) const = default;
};

struct IfEntry {
    u32 else_address;
    u32 end_address;
};
struct CallEntry {
    u32 end_address;
    u32 return_address;
};
struct LoopEntry {
    u32 entry_address;
    u32 end_address;
    u32 downcounter;
};

// The interpreter's flow state, its stacks bounded as there.
struct Flow {
    u32 pc;
    std::vector<IfEntry> ifs;
    std::vector<CallEntry> calls;
    std::vector<LoopEntry> loops;

    std::vector<u32> Key() const {
        std::vector<u32> key{pc, static_cast<u32>(ifs.size())};
        for (const auto& e : ifs) {
            key.insert(key.end(), {e.else_address, e.end_address});
        }
        key.push_back(static_cast<u32>(calls.size()));
        for (const auto& e : calls) {
            key.insert(key.end(), {e.end_address, e.return_address});
        }
        for (const auto& e : loops) {
            key.insert(key.end(), {e.entry_address, e.end_address, e.downcounter});
        }
        return key;
    }
};

template <typename T>
void PushBounded(std::vector<T>& stack, const T& entry, std::size_t capacity) {
    if (stack.size() == capacity) {
        stack.erase(stack.begin());
    }
    stack.push_back(entry);
}

u64 ComponentBits(u32 reg, u32 component_mask) {
    return static_cast<u64>(component_mask & 0xF) << (reg * 4);
}

u32 DestMask(const SwizzlePattern& swizzle) {
    u32 mask = 0;
    for (u32 i = 0; i < 4; ++i) {
        if (swizzle.DestComponentEnabled(i)) {
            mask |= 1u << i;
        }
    }
    return mask;
}

u32 SourceMask(const SwizzlePattern& swizzle, u32 source) {
    u32 mask = 0;
    for (int i = 0; i < 4; ++i) {
        const auto selector = source == 1   ? swizzle.GetSelectorSrc1(i)
                              : source == 2 ? swizzle.GetSelectorSrc2(i)
                                            : swizzle.GetSelectorSrc3(i);
        mask |= 1u << static_cast<u32>(selector);
    }
    return mask;
}

struct Access {
    Written reads;
    Written writes;
    bool unknown = false;
};

void ReadSource(Access& access, SourceRegister reg, u32 components, u32 address_register_index) {
    if (reg.GetRegisterType() == RegisterType::Temporary) {
        access.reads.temporary |= ComponentBits(reg.GetIndex(), components);
    }
    if (address_register_index != 0) {
        access.reads.address |= 1u << (address_register_index - 1);
    }
}

void WriteDest(Access& access, u32 dest, u32 components) {
    if (dest < 0x10) {
        access.writes.output |= ComponentBits(dest, components);
    } else if (dest < 0x20) {
        access.writes.temporary |= ComponentBits(dest - 0x10, components);
    }
}

u8 ConditionReads(Instruction instr) {
    using Op = Instruction::FlowControlType::Op;
    switch (instr.flow_control.op) {
    case Op::JustX:
        return 1;
    case Op::JustY:
        return 2;
    default:
        return 3;
    }
}

// The registers one instruction reads and writes, whatever its flow does.
Access AccessOf(Instruction instr, const SwizzleData& swizzle_data) {
    Access access;
    const OpCode::Info info = instr.opcode.Value().GetInfo();
    switch (info.type) {
    case OpCode::Type::Arithmetic: {
        const SwizzlePattern swizzle{swizzle_data[instr.common.operand_desc_id]};
        const bool inverted = (info.subtype & OpCode::Info::SrcInversed) != 0;
        const u32 index = instr.common.address_register_index;
        if (info.subtype & OpCode::Info::Src1) {
            ReadSource(access, instr.common.GetSrc1(inverted),
                       SourceMask(swizzle, 1),
                       inverted ? 0 : index);
        }
        if (info.subtype & OpCode::Info::Src2) {
            ReadSource(access, instr.common.GetSrc2(inverted),
                       SourceMask(swizzle, 2),
                       inverted ? index : 0);
        }
        if ((info.subtype & OpCode::Info::MOVA) == OpCode::Info::MOVA) {
            access.writes.address |= DestMask(swizzle) & 3;
        } else if (info.subtype & OpCode::Info::CompareOps) {
            access.writes.cond = 3;
        } else if (info.subtype & OpCode::Info::Dest) {
            WriteDest(access, instr.common.dest.Value(), DestMask(swizzle));
        } else {
            access.unknown = true;
        }
        break;
    }
    case OpCode::Type::MultiplyAdd: {
        const SwizzlePattern swizzle{swizzle_data[instr.mad.operand_desc_id]};
        const bool inverted = instr.opcode.Value().EffectiveOpCode() == OpCode::Id::MADI;
        const u32 index = instr.mad.address_register_index;
        ReadSource(access, instr.mad.GetSrc1(inverted),
                   SourceMask(swizzle, 1),
                   0);
        ReadSource(access, instr.mad.GetSrc2(inverted),
                   SourceMask(swizzle, 2),
                   inverted ? 0 : index);
        ReadSource(access, instr.mad.GetSrc3(inverted),
                   SourceMask(swizzle, 3),
                   inverted ? index : 0);
        WriteDest(access, instr.mad.dest.Value(), DestMask(swizzle));
        break;
    }
    default:
        switch (instr.opcode.Value().EffectiveOpCode()) {
        case OpCode::Id::IFC:
        case OpCode::Id::CALLC:
        case OpCode::Id::JMPC:
        case OpCode::Id::BREAKC:
            access.reads.cond = ConditionReads(instr);
            break;
        case OpCode::Id::LOOP:
            access.writes.address = 4;
            break;
        case OpCode::Id::NOP:
        case OpCode::Id::END:
        case OpCode::Id::BREAK:
        case OpCode::Id::CALL:
        case OpCode::Id::CALLU:
        case OpCode::Id::IFU:
        case OpCode::Id::JMPU:
            break;
        default:
            access.unknown = true;
            break;
        }
        break;
    }
    return access;
}

Instruction Fetch(const ProgramCode& code, u32 pc) {
    Instruction instr{};
    if (pc < MAX_PROGRAM_CODE_LENGTH - 1) {
        instr.hex = code[pc];
    } else {
        instr.opcode.Assign(OpCode::Id::END);
    }
    return instr;
}

// The flows that may follow one instruction, as the interpreter steps.
void Successors(const Flow& flow, Instruction instr, const Uniforms& uniforms,
                std::vector<Flow>& out) {
    const u32 old_pc = flow.pc;
    const auto finish = [&](Flow next, bool is_break) {
        ++next.pc;
        u32 next_pc = old_pc + 1;
        for (u32 i = 0; i < 4; i++) {
            if (next.calls.empty() || next.calls.back().end_address != next_pc) {
                break;
            }
            if (i < 3) {
                next.pc = next.calls.back().return_address;
                next_pc = next.pc;
            }
            next.calls.pop_back();
        }
        if (!next.ifs.empty() && next.ifs.back().else_address == old_pc + 1) {
            next.pc = next.ifs.back().end_address;
            next.ifs.pop_back();
        }
        if (!next.loops.empty() && (next.loops.back().end_address == old_pc + 1 || is_break)) {
            LoopEntry& loop = next.loops.back();
            if (!is_break && loop.downcounter > 0) {
                Flow again = next;
                again.loops.back().downcounter--;
                again.pc = loop.entry_address;
                out.push_back(std::move(again));
            }
            next.pc = loop.end_address;
            next.loops.pop_back();
        }
        out.push_back(std::move(next));
    };
    const auto jump = [&](u32 dest) {
        Flow next = flow;
        next.pc = dest - 1;
        return next;
    };
    const auto call = [&] {
        Flow next = flow;
        PushBounded(next.calls,
                    CallEntry{instr.flow_control.dest_offset + instr.flow_control.num_instructions,
                              old_pc + 1},
                    4);
        next.pc = instr.flow_control.dest_offset - 1;
        return next;
    };
    const auto branch_if = [&](bool taken) {
        if (taken) {
            Flow next = flow;
            PushBounded(next.ifs,
                        IfEntry{instr.flow_control.dest_offset,
                                instr.flow_control.dest_offset + instr.flow_control.num_instructions},
                        8);
            return next;
        }
        return jump(instr.flow_control.dest_offset);
    };

    switch (instr.opcode.Value().EffectiveOpCode()) {
    case OpCode::Id::END:
        return;
    case OpCode::Id::IFU:
        finish(branch_if(uniforms.b[instr.flow_control.bool_uniform_id]), false);
        return;
    case OpCode::Id::IFC:
        finish(branch_if(true), false);
        finish(branch_if(false), false);
        return;
    case OpCode::Id::CALL:
        finish(call(), false);
        return;
    case OpCode::Id::CALLU:
        finish(uniforms.b[instr.flow_control.bool_uniform_id] ? call() : flow, false);
        return;
    case OpCode::Id::CALLC:
        finish(call(), false);
        finish(flow, false);
        return;
    case OpCode::Id::JMPU:
        finish(uniforms.b[instr.flow_control.bool_uniform_id] ==
                       !(instr.flow_control.num_instructions & 1)
                   ? jump(instr.flow_control.dest_offset)
                   : flow,
               false);
        return;
    case OpCode::Id::JMPC:
        finish(jump(instr.flow_control.dest_offset), false);
        finish(flow, false);
        return;
    case OpCode::Id::BREAK:
        finish(flow, true);
        return;
    case OpCode::Id::BREAKC:
        finish(flow, true);
        finish(flow, false);
        return;
    case OpCode::Id::LOOP: {
        Flow next = flow;
        PushBounded(next.loops,
                    LoopEntry{old_pc + 1, instr.flow_control.dest_offset + 1u,
                              uniforms.i[instr.flow_control.int_uniform_id].x},
                    4);
        finish(std::move(next), false);
        return;
    }
    default:
        finish(flow, false);
        return;
    }
}

// Reads of a register part that some path writes but this path may not have written yet.
bool ReadsCarriedState(const Written& reads, const Written& must, const Written& may) {
    return (reads.temporary & may.temporary & ~must.temporary) != 0 ||
           (reads.output & may.output & ~must.output) != 0 ||
           (reads.address & may.address & ~must.address) != 0 ||
           (reads.cond & may.cond & ~must.cond) != 0;
}

} // namespace

bool IsUnitStateFree(const ShaderSetup& setup, u32 entry_point, u32 output_mask) {
    constexpr std::size_t MaxSteps = 1 << 16;
    const auto& code = setup.GetProgramCode();
    const auto& swizzle_data = setup.GetSwizzleData();

    std::map<std::vector<u32>, std::pair<Flow, Written>> states;
    std::vector<std::vector<u32>> work;
    Written may;
    std::vector<Flow> next;

    const auto add = [&](const Flow& flow, const Written& written) {
        auto key = flow.Key();
        const auto [it, inserted] = states.try_emplace(key, flow, written);
        if (!inserted) {
            Written merged = it->second.second;
            merged.Intersect(written);
            if (merged == it->second.second) {
                return;
            }
            it->second.second = merged;
        }
        work.push_back(std::move(key));
    };

    add(Flow{entry_point}, Written{});
    std::size_t steps = 0;
    while (!work.empty()) {
        if (++steps > MaxSteps) {
            return false;
        }
        const auto key = std::move(work.back());
        work.pop_back();
        const auto [flow, written] = states.at(key);
        const Instruction instr = Fetch(code, flow.pc);
        const Access access = AccessOf(instr, swizzle_data);
        if (access.unknown) {
            return false;
        }
        may.Unite(access.writes);
        Written after = written;
        after.Unite(access.writes);
        next.clear();
        Successors(flow, instr, setup.uniforms, next);
        for (const Flow& successor : next) {
            add(successor, after);
        }
    }

    Written outputs;
    for (u32 reg = 0; reg < 16; ++reg) {
        if (output_mask & (1u << reg)) {
            outputs.output |= ComponentBits(reg, 0xF);
        }
    }
    for (const auto& [key, state] : states) {
        const auto& [flow, written] = state;
        const Instruction instr = Fetch(code, flow.pc);
        if (ReadsCarriedState(AccessOf(instr, swizzle_data).reads, written, may)) {
            return false;
        }
        if (instr.opcode.Value().EffectiveOpCode() == OpCode::Id::END &&
            ReadsCarriedState(outputs, written, may)) {
            return false;
        }
    }
    return true;
}

bool UnitStateCache::IsUnitStateFree(ShaderSetup& setup, u32 entry_point, u32 output_mask) {
    struct {
        u64 program;
        u64 swizzle;
        u32 entry_point;
        u32 output_mask;
        std::array<bool, 16> b;
        std::array<Common::Vec4<u8>, 4> i;
    } key_data{setup.GetProgramCodeHash(), setup.GetSwizzleDataHash(), entry_point, output_mask,
               setup.uniforms.b, setup.uniforms.i};
    const u64 key = Common::ComputeHash64(&key_data, sizeof(key_data));
    const auto [it, inserted] = results.try_emplace(key, false);
    if (inserted) {
        it->second = Shader::IsUnitStateFree(setup, entry_point, output_mask);
    }
    return it->second;
}

} // namespace Pica::Shader
