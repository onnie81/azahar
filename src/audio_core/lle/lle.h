// Copyright 2018-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <optional>
#include <span>
#include <vector>
#include <boost/serialization/access.hpp>
#include "audio_core/dsp_interface.h"

namespace Core {
class Timing;
}

namespace Memory {
class MemorySystem;
}

namespace AudioCore {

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

    void LoadComponent(std::span<const u8> buffer, std::span<const u8, 0x214> filters) override;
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
