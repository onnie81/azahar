// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <map>
#include <optional>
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

// One bit per register component: a temporary or output component at reg * 4 + lane, the address
// registers a0.x, a0.y, aL and the two condition codes.
struct Components {
    u64 temporary = 0;
    u64 output = 0;
    u8 address = 0;
    u8 cond = 0;

    Components& operator|=(const Components& other) {
        temporary |= other.temporary;
        output |= other.output;
        address |= other.address;
        cond |= other.cond;
        return *this;
    }
    bool operator==(const Components&) const = default;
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

enum class Shape {
    Lanes,  // each destination lane from the same lane of every source
    Dot3,   // every destination lane from lanes xyz of every source
    Dot4,   // from xyzw
    DotH,   // from xyz of the first source and xyzw of the second
    Scalar, // from lane x of the first source
    Mova,   // a0.x and a0.y from lanes x and y
    Compare,
};

// How the interpreter computes an arithmetic operation; nothing for one it leaves unhandled.
std::optional<Shape> ShapeOf(OpCode::Id op) {
    switch (op) {
    case OpCode::Id::ADD:
    case OpCode::Id::MUL:
    case OpCode::Id::MAX:
    case OpCode::Id::MIN:
    case OpCode::Id::SGE:
    case OpCode::Id::SGEI:
    case OpCode::Id::SLT:
    case OpCode::Id::SLTI:
    case OpCode::Id::FLR:
    case OpCode::Id::MOV:
    case OpCode::Id::MAD:
    case OpCode::Id::MADI:
        return Shape::Lanes;
    case OpCode::Id::DP3:
        return Shape::Dot3;
    case OpCode::Id::DP4:
        return Shape::Dot4;
    case OpCode::Id::DPH:
    case OpCode::Id::DPHI:
        return Shape::DotH;
    case OpCode::Id::RCP:
    case OpCode::Id::RSQ:
    case OpCode::Id::EX2:
    case OpCode::Id::LG2:
        return Shape::Scalar;
    case OpCode::Id::MOVA:
        return Shape::Mova;
    case OpCode::Id::CMP:
        return Shape::Compare;
    default:
        return std::nullopt;
    }
}

struct Source {
    SourceRegister reg;
    u32 address_register_index;
    u32 number; // 1 to 3, for the swizzle selectors
};

struct Decoded {
    Shape shape;
    std::vector<Source> sources;
    u32 dest;
    SwizzlePattern swizzle;
};

std::optional<Decoded> Decode(Instruction instr, const SwizzleData& swizzle_data) {
    const OpCode::Info info = instr.opcode.Value().GetInfo();
    const auto shape = ShapeOf(instr.opcode.Value().EffectiveOpCode());
    if (!shape) {
        return std::nullopt;
    }
    if (info.type == OpCode::Type::MultiplyAdd) {
        const bool inverted = instr.opcode.Value().EffectiveOpCode() == OpCode::Id::MADI;
        const u32 index = instr.mad.address_register_index;
        return Decoded{*shape,
                       {{instr.mad.GetSrc1(inverted), 0, 1},
                        {instr.mad.GetSrc2(inverted), inverted ? 0 : index, 2},
                        {instr.mad.GetSrc3(inverted), inverted ? index : 0, 3}},
                       instr.mad.dest.Value(),
                       SwizzlePattern{swizzle_data[instr.mad.operand_desc_id]}};
    }
    const bool inverted = (info.subtype & OpCode::Info::SrcInversed) != 0;
    const u32 index = instr.common.address_register_index;
    Decoded decoded{*shape, {}, instr.common.dest.Value(),
                    SwizzlePattern{swizzle_data[instr.common.operand_desc_id]}};
    if (info.subtype & OpCode::Info::Src1) {
        decoded.sources.push_back({instr.common.GetSrc1(inverted), inverted ? 0 : index, 1});
    }
    if (info.subtype & OpCode::Info::Src2) {
        decoded.sources.push_back({instr.common.GetSrc2(inverted), inverted ? index : 0, 2});
    }
    return decoded;
}

// Whether the value a source gives to one lane may come from an earlier vertex.
bool LaneTainted(const Source& source, const SwizzlePattern& swizzle, u32 lane,
                 const Components& taint) {
    if (source.address_register_index != 0 &&
        (taint.address & (1u << (source.address_register_index - 1)))) {
        return true;
    }
    if (source.reg.GetRegisterType() != RegisterType::Temporary) {
        return false;
    }
    const auto selector = source.number == 1   ? swizzle.GetSelectorSrc1(lane)
                          : source.number == 2 ? swizzle.GetSelectorSrc2(lane)
                                               : swizzle.GetSelectorSrc3(lane);
    return (taint.temporary >> (source.reg.GetIndex() * 4 + static_cast<u32>(selector))) & 1;
}

bool LanesTainted(const Decoded& d, std::size_t source, u32 lanes, const Components& taint) {
    for (u32 lane = 0; lane < 4; ++lane) {
        if ((lanes & (1u << lane)) && source < d.sources.size() &&
            LaneTainted(d.sources[source], d.swizzle, lane, taint)) {
            return true;
        }
    }
    return false;
}

void SetDest(Components& c, u32 dest, u32 lane, bool tainted) {
    u64* bits = dest < 0x10 ? &c.output : dest < 0x20 ? &c.temporary : nullptr;
    if (bits == nullptr) {
        return;
    }
    const u64 bit = u64{1} << ((dest & 0xF) * 4 + lane);
    *bits = tainted ? (*bits | bit) : (*bits & ~bit);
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

// The components one reachable instruction may write.
std::optional<Components> Writes(Instruction instr, const SwizzleData& swizzle_data) {
    Components writes;
    switch (instr.opcode.Value().EffectiveOpCode()) {
    case OpCode::Id::NOP:
    case OpCode::Id::END:
    case OpCode::Id::BREAK:
    case OpCode::Id::BREAKC:
    case OpCode::Id::CALL:
    case OpCode::Id::CALLC:
    case OpCode::Id::CALLU:
    case OpCode::Id::IFU:
    case OpCode::Id::IFC:
    case OpCode::Id::JMPC:
    case OpCode::Id::JMPU:
        return writes;
    case OpCode::Id::LOOP:
        writes.address = 4;
        return writes;
    default:
        break;
    }
    const auto d = Decode(instr, swizzle_data);
    if (!d) {
        return std::nullopt;
    }
    const u32 mask = DestMask(d->swizzle);
    switch (d->shape) {
    case Shape::Mova:
        writes.address = mask & 3;
        break;
    case Shape::Compare:
        writes.cond = 3;
        break;
    default:
        for (u32 lane = 0; lane < 4; ++lane) {
            if (mask & (1u << lane)) {
                SetDest(writes, d->dest, lane, true);
            }
        }
        break;
    }
    return writes;
}

// The taint after one instruction, or nothing when a branch may depend on an earlier vertex.
std::optional<Components> Transfer(Instruction instr, const SwizzleData& swizzle_data,
                                   Components taint) {
    switch (instr.opcode.Value().EffectiveOpCode()) {
    case OpCode::Id::IFC:
    case OpCode::Id::CALLC:
    case OpCode::Id::JMPC:
    case OpCode::Id::BREAKC:
        if (taint.cond & ConditionReads(instr)) {
            return std::nullopt;
        }
        return taint;
    case OpCode::Id::LOOP:
        taint.address &= ~4;
        return taint;
    case OpCode::Id::NOP:
    case OpCode::Id::END:
    case OpCode::Id::BREAK:
    case OpCode::Id::CALL:
    case OpCode::Id::CALLU:
    case OpCode::Id::IFU:
    case OpCode::Id::JMPU:
        return taint;
    default:
        break;
    }
    const auto d = Decode(instr, swizzle_data);
    if (!d) {
        return std::nullopt;
    }
    const u32 mask = DestMask(d->swizzle);
    const auto any_source = [&](u32 lanes_first, u32 lanes_rest) {
        for (std::size_t s = 0; s < d->sources.size(); ++s) {
            if (LanesTainted(*d, s, s == 0 ? lanes_first : lanes_rest, taint)) {
                return true;
            }
        }
        return false;
    };
    Components after = taint;
    switch (d->shape) {
    case Shape::Lanes:
        for (u32 lane = 0; lane < 4; ++lane) {
            if (mask & (1u << lane)) {
                SetDest(after, d->dest, lane, any_source(1u << lane, 1u << lane));
            }
        }
        break;
    case Shape::Dot3:
    case Shape::Dot4:
    case Shape::DotH:
    case Shape::Scalar: {
        const u32 first = d->shape == Shape::Dot4 ? 0xF : d->shape == Shape::Scalar ? 0x1 : 0x7;
        const u32 rest = d->shape == Shape::Dot3 ? 0x7 : d->shape == Shape::Scalar ? 0x0 : 0xF;
        const bool tainted = any_source(first, rest);
        for (u32 lane = 0; lane < 4; ++lane) {
            if (mask & (1u << lane)) {
                SetDest(after, d->dest, lane, tainted);
            }
        }
        break;
    }
    case Shape::Mova:
        for (u32 lane = 0; lane < 2; ++lane) {
            if (mask & (1u << lane)) {
                const u8 bit = static_cast<u8>(1u << lane);
                after.address = any_source(1u << lane, 0) ? (after.address | bit)
                                                          : (after.address & ~bit);
            }
        }
        break;
    case Shape::Compare:
        after.cond = static_cast<u8>((any_source(1, 1) ? 1 : 0) | (any_source(2, 2) ? 2 : 0));
        break;
    }
    return after;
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

} // namespace

bool IsUnitStateFree(const ShaderSetup& setup, u32 entry_point, u32 output_mask) {
    constexpr std::size_t MaxContexts = 1 << 14;
    const auto& code = setup.GetProgramCode();
    const auto& swizzle_data = setup.GetSwizzleData();

    // Every flow state the program can reach, with the ones that may follow it, and every
    // component some reachable instruction writes.
    struct Context {
        Flow flow;
        std::vector<std::size_t> next;
    };
    std::vector<Context> contexts;
    std::map<std::vector<u32>, std::size_t> index_of;
    Components written;
    const auto find = [&](const Flow& flow, std::vector<std::size_t>& work) {
        auto key = flow.Key();
        const auto [it, inserted] = index_of.try_emplace(std::move(key), contexts.size());
        if (inserted) {
            contexts.push_back({flow, {}});
            work.push_back(it->second);
        }
        return it->second;
    };
    std::vector<std::size_t> work;
    find(Flow{entry_point}, work);
    std::vector<Flow> next;
    while (!work.empty()) {
        const std::size_t i = work.back();
        work.pop_back();
        if (contexts.size() > MaxContexts) {
            return false;
        }
        const Flow flow = contexts[i].flow;
        const Instruction instr = Fetch(code, flow.pc);
        const auto writes = Writes(instr, swizzle_data);
        if (!writes) {
            return false;
        }
        written |= *writes;
        next.clear();
        Successors(flow, instr, setup.uniforms, next);
        for (const Flow& successor : next) {
            const std::size_t j = find(successor, work);
            contexts[i].next.push_back(j);
        }
    }

    // A component holds a value from an earlier vertex until this vertex writes it from values of
    // its own. A component the program never writes keeps its initial value for every vertex.
    std::vector<std::optional<Components>> taint(contexts.size());
    taint[0] = written;
    work.assign(1, 0);
    while (!work.empty()) {
        const std::size_t i = work.back();
        work.pop_back();
        const Instruction instr = Fetch(code, contexts[i].flow.pc);
        const auto after = Transfer(instr, swizzle_data, *taint[i]);
        if (!after) {
            return false;
        }
        if (instr.opcode.Value().EffectiveOpCode() == OpCode::Id::END) {
            for (u32 reg = 0; reg < 16; ++reg) {
                if ((output_mask & (1u << reg)) && (after->output & ComponentBits(reg, 0xF))) {
                    return false;
                }
            }
        }
        for (const std::size_t j : contexts[i].next) {
            Components merged = taint[j].value_or(Components{});
            merged |= *after;
            if (!taint[j] || !(merged == *taint[j])) {
                taint[j] = merged;
                work.push_back(j);
            }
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
    static_assert(sizeof(key_data) == 56);
    const u64 key = Common::ComputeHash64(&key_data, sizeof(key_data));
    const auto [it, inserted] = results.try_emplace(key, false);
    if (inserted) {
        it->second = Shader::IsUnitStateFree(setup, entry_point, output_mask);
    }
    return it->second;
}

} // namespace Pica::Shader
