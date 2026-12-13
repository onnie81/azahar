// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <algorithm>
#include <array>
#include <limits>
#include "common/bit_field.h"
#include "common/common_types.h"
#include "common/logging/log.h"
#include "video_core/pica/regs_internal.h"

namespace Pica {

// Class representing implementation details of each internal register
// The set/get pattern is used instead of a bitfield union to allow
// constexpr evaluation.
class RegImplInfo {
private:
    using NeedsSpecialHandlingBF = BitField<0, 1, u16>;
    using SupportsBatchBF = BitField<1, 1, u16>;
    using RegsUntilSpecialBF = BitField<2, 14, u16>;

    u16 raw{};

public:
    constexpr bool NeedsSpecialHandling() const {
        return NeedsSpecialHandlingBF::ExtractValue(raw) != 0;
    }

    constexpr void SetNeedsSpecialHandling() {
        raw = (raw & ~NeedsSpecialHandlingBF::mask) | NeedsSpecialHandlingBF::FormatValue(1);
    }

    constexpr bool SupportsBatch() const {
        return SupportsBatchBF::ExtractValue(raw) != 0;
    }

    constexpr void SetSupportsBatch() {
        raw = (raw & ~SupportsBatchBF::mask) | SupportsBatchBF::FormatValue(1);
    }

    constexpr u16 RegsUntilSpecial() const {
        return RegsUntilSpecialBF::ExtractValue(raw);
    }

    constexpr void SetRegsUntilSpecial(u16 value) {
        raw = (raw & ~RegsUntilSpecialBF::mask) | RegsUntilSpecialBF::FormatValue(value);
    }
};

union CommandHeader {
    u32 hex;
    BitField<0, 16, u32> cmd_id;
    BitField<16, 4, u32> parameter_mask;
    BitField<20, 8, u32> extra_data_length;
    BitField<31, 1, u32> group_commands;
};
static_assert(sizeof(CommandHeader) == sizeof(u32), "CommandHeader has incorrect size!");

consteval std::array<RegImplInfo, RegsInternal::NUM_REGS> BuildRegImplFlagsLUT() {
    std::array<RegImplInfo, RegsInternal::NUM_REGS> table{};

    // Marks the register as needing special handling.
    const auto mark_special = [&table](u32 index) { table[index].SetNeedsSpecialHandling(); };

    // Marks the register as supporting batch writes.
    const auto mark_batch = [&table](u32 index) { table[index].SetSupportsBatch(); };

    // Single registers
    mark_special(PICA_REG_INDEX(irq_request));
    mark_special(PICA_REG_INDEX(pipeline.triangle_topology));
    mark_special(PICA_REG_INDEX(pipeline.restart_primitive));
    mark_special(PICA_REG_INDEX(pipeline.vs_default_attributes_setup.index));
    mark_special(PICA_REG_INDEX(pipeline.trigger_draw));
    mark_special(PICA_REG_INDEX(pipeline.trigger_draw_indexed));
    mark_special(PICA_REG_INDEX(gs.bool_uniforms));
    mark_special(PICA_REG_INDEX(vs.output_mask));
    mark_special(PICA_REG_INDEX(vs.bool_uniforms));

    // Array based registers
    for (u32 i = 0; i < 2; ++i) {
        mark_special(PICA_REG_INDEX(pipeline.command_buffer.trigger[0]) + i);
    }
    for (u32 i = 0; i < 3; ++i) {
        mark_special(PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[0]) + i);
        mark_batch(PICA_REG_INDEX(pipeline.vs_default_attributes_setup.set_value[0]) + i);
    }
    for (u32 i = 0; i < 4; ++i) {
        mark_special(PICA_REG_INDEX(vs.int_uniforms[0]) + i);
        mark_special(PICA_REG_INDEX(gs.int_uniforms[0]) + i);
    }
    for (u32 i = 0; i < 8; ++i) {
        mark_special(PICA_REG_INDEX(gs.uniform_setup.set_value[0]) + i);
        mark_batch(PICA_REG_INDEX(gs.uniform_setup.set_value[0]) + i);
        mark_special(PICA_REG_INDEX(vs.uniform_setup.set_value[0]) + i);
        mark_batch(PICA_REG_INDEX(vs.uniform_setup.set_value[0]) + i);
        mark_special(PICA_REG_INDEX(gs.program.set_word[0]) + i);
        mark_batch(PICA_REG_INDEX(gs.program.set_word[0]) + i);
        mark_special(PICA_REG_INDEX(vs.program.set_word[0]) + i);
        mark_batch(PICA_REG_INDEX(vs.program.set_word[0]) + i);
        mark_special(PICA_REG_INDEX(gs.swizzle_patterns.set_word[0]) + i);
        mark_batch(PICA_REG_INDEX(gs.swizzle_patterns.set_word[0]) + i);
        mark_special(PICA_REG_INDEX(vs.swizzle_patterns.set_word[0]) + i);
        mark_batch(PICA_REG_INDEX(vs.swizzle_patterns.set_word[0]) + i);
        mark_special(PICA_REG_INDEX(lighting.lut_data[0]) + i);
        mark_batch(PICA_REG_INDEX(lighting.lut_data[0]) + i);
        mark_special(PICA_REG_INDEX(texturing.fog_lut_data[0]) + i);
        mark_batch(PICA_REG_INDEX(texturing.fog_lut_data[0]) + i);
        mark_special(PICA_REG_INDEX(texturing.proctex_lut_data[0]) + i);
        mark_batch(PICA_REG_INDEX(texturing.proctex_lut_data[0]) + i);
    }

    // Build distances to next special register.
    u16 regs_since_special = std::numeric_limits<u16>::max();
    for (size_t i = RegsInternal::NUM_REGS; i-- > 0;) {
        if (table[i].NeedsSpecialHandling()) {
            regs_since_special = 0;
        }
        table[i].SetRegsUntilSpecial(regs_since_special);
        if (regs_since_special != std::numeric_limits<u16>::max()) {
            regs_since_special++;
        }
    }

    return table;
}

inline constexpr std::array<RegImplInfo, RegsInternal::NUM_REGS> reg_impl_flags_lut =
    BuildRegImplFlagsLUT();

// Expand a 4-bit mask to 4-byte mask, e.g. 0b0101 -> 0x00FF00FF
inline constexpr std::array<u32, 16> ExpandBitsToBytes = {
    0x00000000, 0x000000ff, 0x0000ff00, 0x0000ffff, 0x00ff0000, 0x00ff00ff, 0x00ffff00, 0x00ffffff,
    0xff000000, 0xff0000ff, 0xff00ff00, 0xff00ffff, 0xffff0000, 0xffff00ff, 0xffffff00, 0xffffffff,
};

// Whether any byte of the IRQ request matches its byte of the IRQ compare value.
inline bool AnyByteMatch(u32 a, u32 b) {
    return ((a & 0xFF) == (b & 0xFF)) || (((a >> 8) & 0xFF) == ((b >> 8) & 0xFF)) ||
           (((a >> 16) & 0xFF) == ((b >> 16) & 0xFF)) || (((a >> 24) & 0xFF) == ((b >> 24) & 0xFF));
}

/**
 * Walks a command list the way the GPU reads it: every write lands in the handler's register
 * file, commands are counted for the interrupt delay and special registers go to the handler.
 * PicaCore draws with it; the GPU front end walks the same lists to get the same registers and
 * counts without drawing.
 *
 * The handler provides:
 *   CommandList& List();
 *   RegsInternal& RegFile();
 *   DelayGenerator& Delay();
 *   void MarkDirty(u32 id);
 *   void MarkDirtyRange(u32 id, u32 count);
 *   void HandleSpecialReg(u32 id, u32 value, bool& stop_requested);
 *   void HandleSpecialRegBatch(u32 id, const u32* values, u32 count);
 *   bool Debugging() const;
 *   void OnRegWritten(u32 id, u32 mask);  (only called while debugging)
 *   void OnRegProcessed(u32 id);          (only called while debugging)
 *
 * This is the main loop for processing GPU command lists. On Azahar, it's the most
 * CPU expensive function (excluding the inner Draw calls) due to applications submitting
 * 10-50 command lists per frame, each with hundreds of commands in them. For this reason,
 * it is important that this function is well optimized to reduce the load on the CPU.
 *
 * Each command in the list has the following properties:
 *  - Commands come in [value (32 bit), header (32 bit)] pairs, most of the time.
 *  - The register ID that the 32 bit value should be written to is stored in the header.
 *  - The mask of bits that should be written comes in the header
 *    (to be able to write individual bytes of the 4-byte register)
 *  - Commands can have an extra length N, which means that N extra words follow
 *    after the header word.
 *    - If group_command is set in the header, N sequential registers are
 *      written to starting from the ID + 1 specified in the header.
 *    - If group_command is not set, the same register is written
 *      to with the N extra words. This is used for things like shader uploads
 *      which has a single register ID.
 *
 * Regarding implementation details, we store all register values in an array,
 * as well as a dirty array to indicate which registers have changed since
 * the last draw. Some registers need special handling, as they are "trigger"
 * registers that start the draw, or store the data in the shader units.
 *
 * To be able to determine if a register is special, we use a lookup table
 * generated by BuildRegImplFlagsLUT(). This allows determining if a register
 * is special or not in O(1). This LUT also determines if a register has
 * support for batch handling (extra_data_length != 0 && group_command == 0)
 * and the amount of commands away from the next special register, useful for
 * sequential writes (extra_data_length != 0 && group_command == 1).
 *
 * As much as possible, we want to target the following optimizations:
 *  - We should prevent branches and jumps to functions if they are not needed.
 *  - We should clearly separate special command handling from normal commands
 *    that are much cheaper to handle.
 *  - Commands with extra length should be processed in batch if possible.
 *  - Vectorization should be used as much as possible.
 *
 * On the other hand, if PICA debugging is enabled we should avoid optimizations
 * that would make debugging more complicated.
 */
template <typename Handler>
class CommandWalker {
public:
    static void Walk(Handler& h) [[hot]] {
        auto& cmd_list = h.List();
        bool stop_requested = false;
        bool skip_fast_path = false;
        while (cmd_list.current_index < cmd_list.length) {
            if (stop_requested) [[unlikely]] {
                break;
            }
            if (cmd_list.current_index % 2 != 0) {
                cmd_list.current_index++;
            }

            // Early path that processes commands in batches of 4. If any of the commands
            // needs special handling or has extra length it stops and falls back to the
            // slower path. This pattern allows the compiler to auto-vectorize the function
            // if the current ISA allows it (that's why we process in batches of 4
            // as most SIMD operations work with 128 bit registers). MSVC is not able to
            // auto-vectorize this part with SSE4.2, due to the LUT read, instead it just
            // unrolls the loop. Other ISAs and/or compilers may be able to do it,
            // that's why it was decided to keep the structure like this.
            if (!h.Debugging()) [[likely]] {
                if (!skip_fast_path) {
                    constexpr u32 batch_size = 4;
                    u32 index = cmd_list.current_index;
                    u32 ids[batch_size], values[batch_size], masks[batch_size];
                    u32 run = 0;

                    while (run < batch_size && index + 1 < cmd_list.length) {
                        const u32 value = cmd_list.head[index];
                        const CommandHeader header{cmd_list.head[index + 1]};

                        // If extra handling is needed stop and fallback to slower path.
                        if (header.extra_data_length != 0 ||
                            header.cmd_id >= RegsInternal::NUM_REGS ||
                            reg_impl_flags_lut[header.cmd_id].NeedsSpecialHandling()) {
                            skip_fast_path = true;
                            break;
                        }

                        ids[run] = header.cmd_id;
                        values[run] = value;
                        masks[run] = header.parameter_mask;
                        ++run;
                        index += 2;
                    }

                    // Process the commands that we have read so far (up to 4).
                    if (run > 0) {
                        h.Delay().AddCommands(run);
                        auto& reg_array = h.RegFile().reg_array;
                        for (u32 i = 0; i < run; ++i) {
                            const u32 id = ids[i];
                            const u32 write_mask = ExpandBitsToBytes[masks[i]];
                            reg_array[id] = (reg_array[id] & ~write_mask) | (values[i] & write_mask);
                            h.MarkDirty(id);
                        }
                        cmd_list.current_index = index;

                        // Continue from the while loop in case we reached the end of the list.
                        continue;
                    }
                }
            }
            // Slow path, command needs special handling.

            skip_fast_path = false;

            // Read the header and the value to write.
            const u32 value = cmd_list.head[cmd_list.current_index++];
            const CommandHeader header{cmd_list.head[cmd_list.current_index++]};

            // Write to the requested PICA register.
            WriteInternalReg(h, header.cmd_id, value, header.parameter_mask, stop_requested);

            // Write any extra paramters as well.
            const u32 count = header.extra_data_length;
            if (count == 0)
                continue;

            if (h.Debugging()) [[unlikely]] {
                // Fallback to per word register writes if debugging is
                // enabled.
                for (u32 i = 0; i < count; ++i) {
                    if (stop_requested) [[unlikely]] {
                        break;
                    }
                    const u32 cmd = header.cmd_id + (header.group_commands ? i + 1 : 0);
                    const u32 extra_value = cmd_list.head[cmd_list.current_index++];
                    WriteInternalReg(h, cmd, extra_value, header.parameter_mask, stop_requested);
                }
            } else {
                // Handle commands with extra length.
                const u32* extra = &cmd_list.head[cmd_list.current_index];
                cmd_list.current_index += count;

                if (!header.group_commands) {
                    // Same register written count times in a row (program/swizzle upload,
                    // LUT, etc.).
                    WriteInternalRegBatch(h, header.cmd_id, extra, count, header.parameter_mask,
                                          stop_requested);
                } else {
                    // Sequential registers written from header.cmd_id+1 to
                    // header.cmd_id+count.
                    WriteInternalRegSequential(h, header.cmd_id + 1, extra, count,
                                               header.parameter_mask, stop_requested);
                }
            }
        }
    }

private:
    static void WriteInternalRegBatch(Handler& h, u32 id, const u32* values, u32 count, u32 mask,
                                      bool& stop_requested) {
        if (id >= RegsInternal::NUM_REGS) [[unlikely]] {
            // Writes to OOB registers are no-op.
            LOG_DEBUG(HW_GPU,
                      "Commandlist tried to write to invalid register 0x{:03X} repeated 0x{:04X} "
                      "times(mask: {:X})",
                      id, count, mask);
            return;
        }

        h.Delay().AddCommands(count);
        const u32 write_mask = ExpandBitsToBytes[mask];
        // Only write the last value to the register array.
        // Batch handlers should take this in mind.
        auto& reg_array = h.RegFile().reg_array;
        reg_array[id] = (reg_array[id] & ~write_mask) | (values[count - 1] & write_mask);
        h.MarkDirty(id);

        if (reg_impl_flags_lut[id].SupportsBatch()) {
            // If the register supports batch then call the handler.
            h.HandleSpecialRegBatch(id, values, count);
        } else if (reg_impl_flags_lut[id].NeedsSpecialHandling()) [[unlikely]] {
            // Unlikely as all special regs that make sense to use batch mode already
            // support batch handling.
            for (u32 i = 0; i < count && !stop_requested; ++i) {
                h.HandleSpecialReg(id, values[i], stop_requested);
            }
        }
    }

    // Handle sequential register writes.
    static void WriteInternalRegSequential(Handler& h, u32 id, const u32* __restrict values,
                                           u32 count, u32 mask, bool& stop_requested) {
        if (id + count > RegsInternal::NUM_REGS) [[unlikely]] {
            // Writes to OOB registers are no-op.
            LOG_DEBUG(HW_GPU,
                      "Commandlist tried to write to invalid register range 0x{:03X}-0x{:03X} "
                      "(mask: {:X})",
                      id, id + count, mask);
            if (id >= RegsInternal::NUM_REGS) {
                return;
            } else {
                count = RegsInternal::NUM_REGS - id;
            }
        }
        const u32 write_mask = ExpandBitsToBytes[mask];
        u32* __restrict dst = &h.RegFile().reg_array[id];
        u32 offset = 0;

        // This code is structured so that it uses the LUT to get the distance from the
        // register ID to the next special register. Then copies the range of normal registers
        // until it reaches the special register which is handled individually, and so on.
        while (offset < count) {
            if (stop_requested) [[unlikely]] {
                break;
            }
            const u32 reg = id + offset;
            // Distance to the next special register, capped by how many writes
            // are actually left in this write. If this register is special this is 0.
            const u32 batch_count =
                std::min<u32>(reg_impl_flags_lut[reg].RegsUntilSpecial(), count - offset);
            if (batch_count > 0) {
                h.Delay().AddCommands(batch_count);

                // Allows the compiler to auto-vectorize thanks to the __restrict keywords.
                // Verified in MSVC that vectorization is happening.
                u32* __restrict batch_dst = dst + offset;
                const u32* __restrict batch_src = values + offset;
                for (u32 i = 0; i < batch_count; ++i) {
                    batch_dst[i] = (batch_dst[i] & ~write_mask) | (batch_src[i] & write_mask);
                }

                h.MarkDirtyRange(reg, batch_count);
                offset += batch_count;
            }
            // Whatever register stopped the batch (if we didn't reach the end)
            // needs individual handling, then resume batching after it.
            if (offset < count) {
                WriteInternalReg(h, id + offset, values[offset], mask, stop_requested);
                ++offset;
            }
        }
    }

    // Handle individual command write.
    static void WriteInternalReg(Handler& h, u32 id, u32 value, u32 mask, bool& stop_requested) {
        if (id >= RegsInternal::NUM_REGS) [[unlikely]] {
            // Writes to OOB registers are no-op.
            LOG_DEBUG(HW_GPU,
                      "Commandlist tried to write to invalid register 0x{:03X} (value: {:08X}, "
                      "mask: {:X})",
                      id, value, mask);
            return;
        }

        h.Delay().AddCommands(1);

        // TODO: Figure out how register masking acts on e.g. vs.uniform_setup.set_value
        auto& reg_array = h.RegFile().reg_array;
        const u32 old_value = reg_array[id];
        const u32 write_mask = ExpandBitsToBytes[mask];
        reg_array[id] = (old_value & ~write_mask) | (value & write_mask);

        const bool debugging = h.Debugging();
        if (debugging) [[unlikely]] {
            h.OnRegWritten(id, mask);
        }

        if (reg_impl_flags_lut[id].NeedsSpecialHandling()) {
            h.HandleSpecialReg(id, value, stop_requested);
        }

        h.MarkDirty(id);

        if (debugging) [[unlikely]] {
            h.OnRegProcessed(id);
        }
    }
};

} // namespace Pica
