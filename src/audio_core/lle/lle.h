// Copyright 2018-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <array>
#include <optional>
#include <span>
#include <vector>
#include <boost/serialization/access.hpp>
#include "audio_core/dsp_interface.h"
#include "audio_core/hle/shared_memory.h"

namespace Core {
class Timing;
}

namespace Memory {
class MemorySystem;
}

namespace AudioCore {

/// Where the firmware is, for HLE to go on from there: the shared regions moved to where HLE has
/// the structures, and the settings of the sources and the mixers the firmware plays with.
struct DspFirmwareState {
    bool started = false;
    std::array<std::vector<u8>, 2> regions;
    std::array<HLE::SourceConfiguration::Configuration, HLE::num_sources> configurations{};
    std::array<std::array<s16, 16>, HLE::num_sources> adpcm_coefficients{};
    HLE::DspConfiguration dsp_configuration{};
    std::array<HLE::SourceStatus::Status, HLE::num_sources> statuses{};
    /// The FCRAM addresses the firmware keeps, sorted. The buffers it plays are among them.
    std::vector<u32> fcram_addresses;
};

class DspLle final : public DspInterface {
public:
    explicit DspLle(Core::System& system, bool multithread, bool use_jit = false);
    explicit DspLle(Core::System& system, Memory::MemorySystem& memory, Core::Timing& timing,
                    bool multithread, bool use_jit = false);
    ~DspLle() override;

    /// Whether the DSP JIT is available on this build and host CPU.
    static bool IsJitSupported();

    static constexpr const char* SliceEventName = "DSP slice";

    /// Where a structure the application shares with the DSP moved, in DSP words. The application
    /// points at the structure or at one of its elements.
    struct Relocation {
        u16 from;
        u16 to;
        u16 size;
        u16 element;
    };

    /**
     * Starts the DSP for an application that ran on HLE so far: loads the component, initializes
     * it as the application did, and moves the shared structures from where HLE has them to where
     * the firmware has them. With aac_decoder, initializes the AAC decoder too, which HLE needs
     * not. frame_semaphore is what the application sets after each audio frame. Returns how the
     * structures moved, or nothing when the DSP did not start.
     */
    std::optional<std::vector<Relocation>> TakeOverFromHle(std::span<const u8> component,
                                                           bool aac_decoder, u16 frame_semaphore);

    /**
     * Takes from the firmware what HLE needs to go on where it is: the shared regions moved to
     * HLE's structures, with relocations, and the current settings, which the firmware is asked
     * for where the two regions disagree. The DSP is left as it was. Returns nothing when the
     * firmware cannot be read.
     */
    std::optional<std::pair<DspFirmwareState, std::vector<Relocation>>> HandOverToHle(
        std::span<const u8> component, u16 frame_semaphore);

    u16 RecvData(u32 register_number) override;
    bool RecvDataIsReady(u32 register_number) const override;
    void SendData(u32 register_number, u16 value) override;
    bool SendDataIsEmpty(u32 register_number) const override;
    void SetSemaphore(u16 semaphore_value) override;
    std::vector<u8> PipeRead(DspPipe pipe_number, std::size_t length) override;
    std::size_t GetPipeReadableSize(DspPipe pipe_number) const override;
    void PipeWrite(DspPipe pipe_number, std::span<const u8> buffer) override;

    void SetInterruptHandler(
        std::function<void(Service::DSP::InterruptType type, DspPipe pipe)> handler) override;

    void LoadComponent(const std::span<const u8> buffer) override;
    void UnloadComponent() override;

private:
    Core::System& system;
    struct Impl;
    std::unique_ptr<Impl> impl;

    template <class Archive>
    void serialize(Archive& ar, const unsigned int);
    friend class boost::serialization::access;
};

} // namespace AudioCore
