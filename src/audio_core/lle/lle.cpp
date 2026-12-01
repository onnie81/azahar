// Copyright 2018-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>
#include <boost/serialization/array.hpp>
#include <boost/serialization/base_object.hpp>
#include <boost/serialization/deque.hpp>
#include <boost/serialization/vector.hpp>
#include <teakra/teakra.h>
#include "audio_core/hle/decoder.h"
#include "audio_core/hle/shared_memory.h"
#include "audio_core/lle/lle.h"
#include "common/archives.h"
#include "common/assert.h"
#include "common/bit_field.h"
#include "common/scope_exit.h"
#include "common/swap.h"
#include "common/thread.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/service/cfg/cfg.h"
#include "core/hle/service/dsp/dsp_dsp.h"

namespace AudioCore {

enum class SegmentType : u8 {
    ProgramA = 0,
    ProgramB = 1,
    Data = 2,
};

class Dsp1 {
public:
    explicit Dsp1(std::span<const u8> raw);

    struct Header {
        std::array<u8, 0x100> signature;
        std::array<u8, 0x4> magic;
        u32_le binary_size;
        u16_le memory_layout;
        INSERT_PADDING_BYTES(3);
        SegmentType special_segment_type;
        u8 num_segments;
        union {
            BitField<0, 1, u8> recv_data_on_start;
            BitField<1, 1, u8> load_special_segment;
        };
        u32_le special_segment_address;
        u32_le special_segment_size;
        u64_le zero;
        struct Segment {
            u32_le offset;
            u32_le address;
            u32_le size;
            INSERT_PADDING_BYTES(3);
            SegmentType memory_type;
            std::array<u8, 0x20> sha256;
        };
        std::array<Segment, 10> segments;
    };
    static_assert(sizeof(Header) == 0x300);

    struct Segment {
        std::vector<u8> data;
        SegmentType memory_type;
        u32 target;
    };

    std::vector<Segment> segments;
    bool recv_data_on_start;
    bool load_special_segment;
    SegmentType special_segment_type;
    u32 special_segment_address;
    u32 special_segment_size;
};

Dsp1::Dsp1(std::span<const u8> raw) {
    Header header;
    std::memcpy(&header, raw.data(), sizeof(header));
    recv_data_on_start = header.recv_data_on_start != 0;
    load_special_segment = header.load_special_segment != 0;
    special_segment_type = header.special_segment_type;
    special_segment_address = header.special_segment_address;
    special_segment_size = header.special_segment_size;
    segments.reserve(header.num_segments);
    for (u32 i = 0; i < header.num_segments; ++i) {
        Segment segment;
        segment.data =
            std::vector<u8>(raw.begin() + header.segments[i].offset,
                            raw.begin() + header.segments[i].offset + header.segments[i].size);
        segment.memory_type = header.segments[i].memory_type;
        segment.target = header.segments[i].address;
        segments.push_back(std::move(segment));
    }
}

struct PipeStatus {
    u16_le waddress;
    u16_le bsize;
    u16_le read_bptr;
    u16_le write_bptr;
    u8 slot_index;
    u8 flags;

    static constexpr u16 WrapBit = 0x8000;
    static constexpr u16 PtrMask = 0x7FFF;

    bool IsFull() const {
        return (read_bptr ^ write_bptr) == WrapBit;
    }

    bool IsEmpty() const {
        return (read_bptr ^ write_bptr) == 0;
    }

    /*
     * IsWrapped: Are read and write pointers not in the same pass.
     * false:  ----[xxxx]----
     * true:   xxxx]----[xxxx (data is wrapping around the end)
     */
    bool IsWrapped() const {
        return (read_bptr ^ write_bptr) >= WrapBit;
    }
};

static_assert(sizeof(PipeStatus) == 10);

enum class PipeDirection : u8 {
    DSPtoCPU = 0,
    CPUtoDSP = 1,
};

static u8 PipeIndexToSlotIndex(u8 pipe_index, PipeDirection direction) {
    return (pipe_index << 1) + static_cast<u8>(direction);
}

struct DspLle::Impl final {
    Impl(Core::Timing& timing, Memory::MemorySystem& memory, bool multithread, bool use_jit)
        : teakra(Teakra::UserConfig{.dsp_memory = memory.GetDspMemory(0), .use_jit = use_jit}),
          core_timing(timing), multithread(multithread) {
        teakra_slice_event = core_timing.RegisterEvent(
            DspLle::SliceEventName,
            [this](u64, int late) { TeakraSliceEvent(static_cast<u64>(late)); });
    }

    ~Impl() {
        StopTeakraThread();
    }

    Teakra::Teakra teakra;
    u16 pipe_base_waddr = 0;

    bool semaphore_signaled = false;
    bool data_signaled = false;

    Core::Timing& core_timing;
    Core::TimingEventType* teakra_slice_event;
    std::atomic<bool> loaded = false;

    const bool multithread;
    std::thread teakra_thread;
    Common::Barrier teakra_slice_barrier{2};
    std::atomic<bool> stop_signal = false;
    std::size_t stop_generation;

    static constexpr u32 DspDataOffset = 0x40000;
    static constexpr u32 TeakraSlice = 16384;

    // Simulates the delay between the guest application writing commands and the DSP hardware
    // receiving them. Without this delay, the events would arrive too quickly which causes issues
    // inside the DSP firmware. Measured on a real console, and takes about 2650 cycles on average.
    static constexpr u64 HostWriteLatency = 2650;

    // In multi-thread mode the DSP thread runs in steps of at most this many cycles, so that it
    // sees writes queued while it runs.
    static constexpr u64 HostWritePollInterval = 2048;

    enum class HostWriteKind : u8 {
        Semaphore,
        Data,
    };
    struct HostWrite {
        u64 arrival_cycle;
        HostWriteKind kind;
        u8 index;
        u16 value;

        template <class Archive>
        void serialize(Archive& ar, const unsigned int) {
            ar & arrival_cycle;
            ar & kind;
            ar & index;
            ar & value;
        }
    };
    std::mutex host_mutex;
    std::deque<HostWrite> host_writes;
    std::array<bool, 3> index_data_pending{};
    u64 last_arrival = 0;

    // DSP cycles run since the component was loaded.
    std::atomic<u64> dsp_cycles = 0;
    // The end of the DSP step being run, an uper bound for the DSP's position and for the cycle
    // of anything the step raises.
    std::atomic<u64> step_end = 0;
    // The DSP cycle that matches ARM tick sync_ticks. In single-thread mode a slice runs ahead,
    // so this is the end of the last slice run. In multi-thread mode it is the start of the
    // slice the DSP thread is running.
    u64 sync_cycles = 0;
    s64 sync_ticks = 0;

    void QueueHostWrite(HostWriteKind kind, u8 index, u16 value) {
        const s64 elapsed = std::max<s64>(core_timing.GetGlobalTicks() - sync_ticks, 0);
        // The DSP runs at half the ARM clock.
        const u64 arm_cycles = sync_cycles + static_cast<u64>(elapsed) / 2;
        // When the DSP is ahead of the ARM, the latency counts from the end of its current step,
        // so that a write never arrives sooner than that after the DSP's position.
        std::lock_guard lock(host_mutex);
        const u64 arrival =
            std::max(std::max(arm_cycles, step_end.load()) + HostWriteLatency, last_arrival);
        last_arrival = arrival;
        host_writes.push_back({arrival, kind, index, value});
    }

    void ApplyHostWrite(const HostWrite& write) {
        if (write.kind == HostWriteKind::Semaphore) {
            teakra.SetSemaphore(write.value);
            return;
        }
        {
            std::lock_guard lock(host_mutex);
            index_data_pending[write.index] = false;
        }
        teakra.SendData(write.index, write.value);
    }

    void ResetTiming() {
        {
            std::lock_guard lock(host_mutex);
            host_writes.clear();
            index_data_pending = {};
            last_arrival = 0;
        }
        {
            std::lock_guard lock(interrupt_mutex);
            pending_interrupts.clear();
        }
        step_end = 0;
        dsp_cycles = 0;
        sync_cycles = 0;
        sync_ticks = core_timing.GetGlobalTicks();
    }

    // Interrupts for the ARM are delivered on the emulation thread once the ARM has synced past
    // the slice that raised them.
    // A pipe interrupt of the debug pipe drains the pipe instead, as the 3DS does.
    struct PendingInterrupt {
        u64 cycle;
        Service::DSP::InterruptType type;
        DspPipe pipe;

        template <class Archive>
        void serialize(Archive& ar, const unsigned int) {
            ar & cycle;
            ar & type;
            ar & pipe;
        }
    };
    std::mutex interrupt_mutex;
    std::deque<PendingInterrupt> pending_interrupts;
    std::function<void(Service::DSP::InterruptType type, DspPipe pipe)> interrupt_handler;

    // While the DSP is started for an application that already started it, its interrupts are
    // not for the application.
    std::atomic<bool> replaying = false;

    // After a takeover from HLE the first frames are not right yet: they are silenced, and the
    // sound fades in after them.
    static constexpr u32 TakeOverMuteSamples = 2 * samples_per_frame + 16;
    static constexpr u32 TakeOverFadeSamples = samples_per_frame;
    std::atomic<u32> takeover_samples = std::numeric_limits<u32>::max();

    std::array<s16, 2> ShapeTakeOver(std::array<s16, 2> sample) {
        if (replaying) {
            return {};
        }
        const u32 n = takeover_samples;
        if (n >= TakeOverMuteSamples + TakeOverFadeSamples) {
            return sample;
        }
        takeover_samples = n + 1;
        if (n < TakeOverMuteSamples) {
            return {};
        }
        const s32 gain = static_cast<s32>(n - TakeOverMuteSamples);
        for (auto& channel : sample) {
            channel = static_cast<s16>(channel * gain / static_cast<s32>(TakeOverFadeSamples));
        }
        return sample;
    }

    void QueueInterrupt(Service::DSP::InterruptType type, DspPipe pipe) {
        if (replaying) {
            return;
        }
        std::lock_guard lock(interrupt_mutex);
        pending_interrupts.push_back({step_end, type, pipe});
    }

    void DeliverInterrupts() {
        std::vector<PendingInterrupt> interrupts;
        {
            std::lock_guard lock(interrupt_mutex);
            while (!pending_interrupts.empty() && pending_interrupts.front().cycle <= sync_cycles) {
                interrupts.push_back(pending_interrupts.front());
                pending_interrupts.pop_front();
            }
        }
        for (const auto& interrupt : interrupts) {
            if (!loaded) {
                continue;
            }
            if (interrupt.type == Service::DSP::InterruptType::Pipe &&
                interrupt.pipe == DspPipe::Debug) {
                ReadPipe(0, GetPipeReadableSize(0));
            } else if (interrupt_handler) {
                interrupt_handler(interrupt.type, interrupt.pipe);
            }
        }
    }

    void SetSemaphore(u16 value) {
        QueueHostWrite(HostWriteKind::Semaphore, 0, value);
    }

    void SendData(u8 index, u16 value) {
        {
            std::lock_guard lock(host_mutex);
            index_data_pending[index] = true;
        }
        QueueHostWrite(HostWriteKind::Data, index, value);
    }

    bool SendDataIsEmpty(u8 index) {
        std::lock_guard lock(host_mutex);
        return !index_data_pending[index] && teakra.SendDataIsEmpty(index);
    }

    // Runs the DSP, applying queued host writes when appropriate.
    void RunTeakra(u64 cycles) {
        const u64 end = dsp_cycles + cycles;
        while (true) {
            const u64 now = dsp_cycles;
            u64 next_arrival = std::numeric_limits<u64>::max();
            std::vector<HostWrite> ready;
            {
                std::lock_guard lock(host_mutex);
                while (!host_writes.empty() && host_writes.front().arrival_cycle <= now) {
                    ready.push_back(host_writes.front());
                    host_writes.pop_front();
                }
                if (!host_writes.empty()) {
                    next_arrival = host_writes.front().arrival_cycle;
                }
            }
            for (const auto& write : ready) {
                ApplyHostWrite(write);
            }
            if (now >= end) {
                break;
            }
            u64 step = std::min(end - now, next_arrival - now);
            if (multithread) {
                step = std::min(step, HostWritePollInterval);
            }
            step_end = now + step;
            teakra.Run(static_cast<unsigned>(step));
            dsp_cycles = now + step;
        }
    }

    void TeakraThread(bool slice_done) {
        while (true) {
            if (!std::exchange(slice_done, false)) {
                RunTeakra(TeakraSlice);
            }
            teakra_slice_barrier.Sync();
            if (stop_signal) {
                if (stop_generation == teakra_slice_barrier.Generation())
                    break;
            }
        }
        stop_signal = false;
    }

    void StopTeakraThread() {
        if (teakra_thread.joinable()) {
            stop_generation = teakra_slice_barrier.Generation() + 1;
            stop_signal = true;
            teakra_slice_barrier.Sync();
            teakra_thread.join();
        }
    }

    void RunTeakraSlice() {
        if (multithread) {
            if (!teakra_thread.joinable()) {
                // Stopping the thread finishes the slice it runs, which is then not run again.
                const bool slice_done = dsp_cycles > sync_cycles;
                teakra_thread = std::thread(&Impl::TeakraThread, this, slice_done);
            }
            teakra_slice_barrier.Sync();
            sync_cycles += TeakraSlice;
        } else {
            RunTeakra(TeakraSlice);
            sync_cycles = dsp_cycles;
        }
        sync_ticks = core_timing.GetGlobalTicks();
        DeliverInterrupts();
    }

    void TeakraSliceEvent(u64 late) {
        RunTeakraSlice();
        u64 next = TeakraSlice * 2; // DSP runs at clock rate half of the CPU rate
        if (next < late)
            next = 0;
        else
            next -= late;
        core_timing.ScheduleEvent(next, teakra_slice_event, 0);
    }

    u8* GetDspDataPointer(u32 baddr) {
        uint8_t* memory = teakra.GetDspMemory();
        return &memory[DspDataOffset + baddr];
    }

    const u8* GetDspDataPointer(u32 baddr) const {
        const uint8_t* memory = teakra.GetDspMemory();
        return &memory[DspDataOffset + baddr];
    }

    PipeStatus GetPipeStatus(u8 pipe_index, PipeDirection direction) const {
        u8 slot_index = PipeIndexToSlotIndex(pipe_index, direction);
        PipeStatus pipe_status;
        std::memcpy(&pipe_status,
                    GetDspDataPointer(pipe_base_waddr * 2 + slot_index * sizeof(PipeStatus)),
                    sizeof(PipeStatus));
        ASSERT(pipe_status.slot_index == slot_index);
        return pipe_status;
    }

    void UpdatePipeStatus(const PipeStatus& pipe_status) {
        u8 slot_index = pipe_status.slot_index;
        u8* status_address =
            GetDspDataPointer(pipe_base_waddr * 2 + slot_index * sizeof(PipeStatus));
        if (slot_index % 2 == 0) {
            std::memcpy(status_address + 4, &pipe_status.read_bptr, sizeof(u16));
        } else {
            std::memcpy(status_address + 6, &pipe_status.write_bptr, sizeof(u16));
        }
    }

    void WritePipe(u8 pipe_index, std::span<const u8> data) {
        PipeStatus pipe_status = GetPipeStatus(pipe_index, PipeDirection::CPUtoDSP);
        bool need_update = false;
        const u8* buffer_ptr = data.data();
        u16 bsize = static_cast<u16>(data.size());
        while (bsize != 0) {
            ASSERT_MSG(!pipe_status.IsFull(), "Pipe is Full");
            u16 write_bend;
            if (pipe_status.IsWrapped())
                write_bend = pipe_status.read_bptr & PipeStatus::PtrMask;
            else
                write_bend = pipe_status.bsize;
            u16 write_bbegin = pipe_status.write_bptr & PipeStatus::PtrMask;
            ASSERT_MSG(write_bend > write_bbegin,
                       "Pipe is in inconsistent state: end {:04X} <= begin {:04X}, size {:04X}",
                       write_bend, write_bbegin, pipe_status.bsize);
            u16 write_bsize = std::min<u16>(bsize, write_bend - write_bbegin);
            std::memcpy(GetDspDataPointer(pipe_status.waddress * 2 + write_bbegin), buffer_ptr,
                        write_bsize);
            buffer_ptr += write_bsize;
            pipe_status.write_bptr += write_bsize;
            bsize -= write_bsize;
            ASSERT_MSG((pipe_status.write_bptr & PipeStatus::PtrMask) <= pipe_status.bsize,
                       "Pipe is in inconsistent state: write > size");
            if ((pipe_status.write_bptr & PipeStatus::PtrMask) == pipe_status.bsize) {
                pipe_status.write_bptr &= PipeStatus::WrapBit;
                pipe_status.write_bptr ^= PipeStatus::WrapBit;
            }
            need_update = true;
        }
        if (need_update) {
            UpdatePipeStatus(pipe_status);
            while (!SendDataIsEmpty(2))
                RunTeakraSlice();
            SendData(2, pipe_status.slot_index);
        }
    }

    std::vector<u8> ReadPipe(u8 pipe_index, u16 bsize) {
        PipeStatus pipe_status = GetPipeStatus(pipe_index, PipeDirection::DSPtoCPU);
        bool need_update = false;
        std::vector<u8> data(bsize);
        u8* buffer_ptr = data.data();
        while (bsize != 0) {
            ASSERT_MSG(!pipe_status.IsEmpty(), "Pipe is empty");
            u16 read_bend;
            if (pipe_status.IsWrapped()) {
                read_bend = pipe_status.bsize;
            } else {
                read_bend = pipe_status.write_bptr & PipeStatus::PtrMask;
            }
            u16 read_bbegin = pipe_status.read_bptr & PipeStatus::PtrMask;
            ASSERT(read_bend > read_bbegin);
            u16 read_bsize = std::min<u16>(bsize, read_bend - read_bbegin);
            std::memcpy(buffer_ptr, GetDspDataPointer(pipe_status.waddress * 2 + read_bbegin),
                        read_bsize);
            buffer_ptr += read_bsize;
            pipe_status.read_bptr += read_bsize;
            bsize -= read_bsize;
            ASSERT_MSG((pipe_status.read_bptr & PipeStatus::PtrMask) <= pipe_status.bsize,
                       "Pipe is in inconsistent state: read > size");
            if ((pipe_status.read_bptr & PipeStatus::PtrMask) == pipe_status.bsize) {
                pipe_status.read_bptr &= PipeStatus::WrapBit;
                pipe_status.read_bptr ^= PipeStatus::WrapBit;
            }
            need_update = true;
        }
        if (need_update) {
            UpdatePipeStatus(pipe_status);
            while (!SendDataIsEmpty(2))
                RunTeakraSlice();
            SendData(2, pipe_status.slot_index);
        }
        return data;
    }
    u16 GetPipeReadableSize(u8 pipe_index) const {
        PipeStatus pipe_status = GetPipeStatus(pipe_index, PipeDirection::DSPtoCPU);
        u16 size = pipe_status.write_bptr - pipe_status.read_bptr;
        if (pipe_status.IsWrapped()) {
            size += pipe_status.bsize;
        }
        return size & PipeStatus::PtrMask;
    }

    void LoadComponent(std::span<const u8> buffer, std::span<const u8> special_segment) {
        if (loaded) {
            LOG_ERROR(Audio_DSP, "Component already loaded!");
            return;
        }

        teakra.Reset();
        ResetTiming();

        Dsp1 dsp(buffer);
        auto dsp_memory = teakra.GetDspMemory();
        u8* program = dsp_memory;
        u8* data = dsp_memory + DspDataOffset;
        for (const auto& segment : dsp.segments) {
            if (segment.memory_type == SegmentType::ProgramA ||
                segment.memory_type == SegmentType::ProgramB) {
                std::memcpy(program + segment.target * 2, segment.data.data(), segment.data.size());
            } else if (segment.memory_type == SegmentType::Data) {
                std::memcpy(data + segment.target * 2, segment.data.data(), segment.data.size());
            }
        }

        if (dsp.load_special_segment) {
            LoadSpecialSegment(dsp, special_segment);
        }

        core_timing.ScheduleEvent(TeakraSlice, teakra_slice_event, 0);

        // Wait for initialization
        if (dsp.recv_data_on_start) {
            for (u8 i = 0; i < 3; ++i) {
                do {
                    while (!teakra.RecvDataIsReady(i))
                        RunTeakraSlice();
                } while (teakra.RecvData(i) != 1);
            }
        }

        // Get pipe base address
        while (!teakra.RecvDataIsReady(2))
            RunTeakraSlice();
        pipe_base_waddr = teakra.RecvData(2);

        loaded = true;
    }

    // Runs the DSP until a pipe has the bytes asked for, and gives up after a while
    bool WaitForPipe(u8 pipe, u16 size) {
        constexpr int MaxSlices = 4096;
        for (int i = 0; i < MaxSlices && GetPipeReadableSize(pipe) < size; ++i) {
            RunTeakraSlice();
        }
        return GetPipeReadableSize(pipe) >= size;
    }

    // Sends the initialization request the application sends after loading the component, and
    // returns the addresses of the shared structures the DSP replies with.
    std::optional<std::vector<u16>> ReplayInitialize() {
        ASSERT(replaying);
        constexpr u8 AudioPipe = static_cast<u8>(DspPipe::Audio);
        const auto wait_for = [this](u16 size) { return WaitForPipe(AudioPipe, size); };
        // The application writes the request, then sets a semaphore bit to have the DSP read it.
        constexpr u16 ApplicationSemaphore = 0x4000;
        const std::array<u8, 4> initialize{};
        WritePipe(AudioPipe, initialize);
        SetSemaphore(ApplicationSemaphore);
        if (!wait_for(sizeof(u16))) {
            return std::nullopt;
        }
        u16 count;
        std::memcpy(&count, ReadPipe(AudioPipe, sizeof(u16)).data(), sizeof(u16));
        const u16 size = static_cast<u16>(count * sizeof(u16));
        if (count == 0 || !wait_for(size)) {
            return std::nullopt;
        }
        std::vector<u16> addresses(count);
        std::memcpy(addresses.data(), ReadPipe(AudioPipe, size).data(), size);
        // Then it sets the bit again, which starts the audio frames.
        SetSemaphore(ApplicationSemaphore);
        for (int i = 0; i < 4; ++i) {
            RunTeakraSlice();
        }
        return addresses;
    }

    // The firmware takes a frame only when its counter follows the last frame it took. Frames with
    // counters from 4, the first one it takes, are run until one is in the same region as `last`,
    // and the words that track those counters are then set as if it had taken `last` and the frame
    // before. `last` is the frame before the one the application wrote last.
    void ReplayFrameCounter(u16 last, u16 frame_semaphore) {
        ASSERT(replaying);
        constexpr u32 FrameCounter = 0xBFFF;
        constexpr u32 RegionStride = 0x10000;
        constexpr u32 DataWords = 0x20000;
        constexpr int FrameSlices = 64;
        const auto word = [this](u32 address) {
            u16 value;
            std::memcpy(&value, GetDspDataPointer(address * 2), sizeof(u16));
            return value;
        };
        const auto shared = [](u32 address) {
            return (address & 0xFFFF) >= 0x8000 && (address & 0xFFFF) < 0xC000;
        };
        std::vector<u16> start(DataWords);
        for (u32 address = 0; address < DataWords; ++address) {
            start[address] = word(address);
        }
        // For each word, whether it follows the counters so far and its value after each frame
        std::vector<bool> follows(DataWords, true);
        std::vector<bool> changed(DataWords, false);
        std::vector<u16> previous = start;
        u16 counter = 4;
        while (true) {
            const u16 value = counter;
            std::memcpy(GetDspDataPointer((FrameCounter + (counter % 2) * RegionStride) * 2),
                        &value, sizeof(u16));
            SetSemaphore(frame_semaphore);
            for (int i = 0; i < FrameSlices; ++i) {
                RunTeakraSlice();
            }
            for (u32 address = 0; address < DataWords; ++address) {
                if (shared(address) || !follows[address]) {
                    continue;
                }
                const u16 now = word(address);
                if (now != previous[address]) {
                    changed[address] = true;
                    follows[address] = now == counter || now == static_cast<u16>(counter - 1);
                }
                previous[address] = now;
            }
            if (counter % 2 == last % 2 && counter > 4) {
                break;
            }
            ++counter;
        }
        for (u32 address = 0; address < DataWords; ++address) {
            if (shared(address) || !follows[address] || !changed[address]) {
                continue;
            }
            const u16 now = word(address);
            if (now != counter && now != static_cast<u16>(counter - 1)) {
                continue;
            }
            const u16 value = now == counter ? last : static_cast<u16>(last - 1);
            std::memcpy(GetDspDataPointer(address * 2), &value, sizeof(u16));
        }
    }

    // Initializes the AAC decoder as applications do
    bool ReplayAacDecoderInit() {
        ASSERT(replaying);
        constexpr u8 BinaryPipe = static_cast<u8>(DspPipe::Binary);
        HLE::BinaryMessage request{};
        request.header.codec = HLE::DecoderCodec::DecodeAAC;
        request.header.cmd = HLE::DecoderCommand::Init;
        request.header.result = HLE::ResultStatus::Success;
        request.decode_aac_init = {1, 0xFFFFFFFF, 1, 0, 1, 0x20};
        WritePipe(BinaryPipe, {reinterpret_cast<const u8*>(&request), sizeof(request)});
        if (!WaitForPipe(BinaryPipe, sizeof(HLE::BinaryMessage))) {
            return false;
        }
        HLE::BinaryMessage response;
        std::memcpy(&response, ReadPipe(BinaryPipe, sizeof(response)).data(), sizeof(response));
        return response.header.result == HLE::ResultStatus::Success;
    }

    void LoadSpecialSegment(const Dsp1& dsp, std::span<const u8> special_segment) {
        const bool is_program = dsp.special_segment_type == SegmentType::ProgramA ||
                                dsp.special_segment_type == SegmentType::ProgramB;
        const u32 space_words = is_program ? 0x20000 : 0x10000;
        const u32 address = dsp.special_segment_address;
        const u32 size = dsp.special_segment_size;
        if (static_cast<u8>(dsp.special_segment_type) > static_cast<u8>(SegmentType::Data) ||
            address >= space_words || address + size / 2 > space_words ||
            size > special_segment.size()) {
            LOG_ERROR(Audio_DSP, "Invalid special segment type={} address=0x{:X} size=0x{:X}",
                      static_cast<u8>(dsp.special_segment_type), address, size);
            return;
        }
        u8* base = teakra.GetDspMemory() + (is_program ? 0 : DspDataOffset);
        std::memcpy(base + address * 2, special_segment.data(), size);
    }

    template <class Archive>
    void serialize(Archive& ar) {
        // The thread is started again with the next slice.
        StopTeakraThread();
        bool is_loaded = loaded;
        u64 cycles = dsp_cycles;
        u64 end = step_end;
        std::vector<u8> teakra_state;
        if (Archive::is_saving::value) {
            teakra_state = teakra.SaveState();
        }
        ar & is_loaded;
        ar & pipe_base_waddr;
        ar & semaphore_signaled;
        ar & data_signaled;
        ar & host_writes;
        ar & index_data_pending;
        ar & last_arrival;
        ar & cycles;
        ar & end;
        ar & sync_cycles;
        ar & sync_ticks;
        ar & pending_interrupts;
        ar & teakra_state;
        if (Archive::is_loading::value) {
            if (!teakra.LoadState(teakra_state)) {
                throw std::runtime_error("Invalid DSP state");
            }
            loaded = is_loaded;
            dsp_cycles = cycles;
            step_end = end;
            if (!multithread) {
                sync_cycles = dsp_cycles;
            }
        }
    }

    void UnloadComponent() {
        if (!loaded) {
            LOG_ERROR(Audio_DSP, "Component not loaded!");
            return;
        }

        loaded = false;

        // Send finalization signal via command/reply register 2
        constexpr u16 FinalizeSignal = 0x8000;
        while (!SendDataIsEmpty(2))
            RunTeakraSlice();

        SendData(2, FinalizeSignal);

        // Wait for completion
        while (!teakra.RecvDataIsReady(2))
            RunTeakraSlice();

        teakra.RecvData(2); // discard the value

        core_timing.UnscheduleEvent(teakra_slice_event, 0);
        StopTeakraThread();
    }
};

u16 DspLle::RecvData(u32 register_number) {
    while (!impl->teakra.RecvDataIsReady(register_number)) {
        impl->RunTeakraSlice();
    }
    return impl->teakra.RecvData(static_cast<u8>(register_number));
}

bool DspLle::RecvDataIsReady(u32 register_number) const {
    return impl->teakra.RecvDataIsReady(register_number);
}

void DspLle::SendData(u32 register_number, u16 value) {
    if (register_number >= 3) {
        LOG_ERROR(Audio_DSP, "Invalid register_number {}", register_number);
        return;
    }
    const u8 index = static_cast<u8>(register_number);
    while (!impl->SendDataIsEmpty(index)) {
        impl->RunTeakraSlice();
    }
    impl->SendData(index, value);
}

bool DspLle::SendDataIsEmpty(u32 register_number) const {
    if (register_number >= 3) {
        LOG_ERROR(Audio_DSP, "Invalid register_number {}", register_number);
        return true;
    }
    return impl->SendDataIsEmpty(static_cast<u8>(register_number));
}

void DspLle::SetSemaphore(u16 semaphore_value) {
    impl->SetSemaphore(semaphore_value);
}

std::vector<u8> DspLle::PipeRead(DspPipe pipe_number, std::size_t length) {
    return impl->ReadPipe(static_cast<u8>(pipe_number), static_cast<u16>(length));
}

std::size_t DspLle::GetPipeReadableSize(DspPipe pipe_number) const {
    return impl->GetPipeReadableSize(static_cast<u8>(pipe_number));
}

void DspLle::PipeWrite(DspPipe pipe_number, std::span<const u8> buffer) {
    impl->WritePipe(static_cast<u8>(pipe_number), buffer);
}

void DspLle::SetInterruptHandler(
    std::function<void(Service::DSP::InterruptType type, DspPipe pipe)> handler) {
    impl->interrupt_handler = std::move(handler);
    auto Signal = [this](Service::DSP::InterruptType type, DspPipe pipe) {
        impl->QueueInterrupt(type, pipe);
    };

    impl->teakra.SetRecvDataHandler(0, [this, Signal]() {
        if (!impl->loaded) {
            return;
        }
        Signal(Service::DSP::InterruptType::Zero, static_cast<DspPipe>(0));
    });
    impl->teakra.SetRecvDataHandler(1, [this, Signal]() {
        if (!impl->loaded) {
            return;
        }
        Signal(Service::DSP::InterruptType::One, static_cast<DspPipe>(0));
    });

    auto ProcessPipeEvent = [this, Signal](bool event_from_data) {
        if (!impl->loaded)
            return;

        auto& teakra = impl->teakra;
        if (event_from_data) {
            impl->data_signaled = true;
        } else {
            if ((teakra.GetSemaphore() & 0x8000) == 0)
                return;
            // The dsp module clears the bit every time it handles the interrupt.
            teakra.ClearSemaphore(0x8000);
            impl->semaphore_signaled = true;
        }
        if (impl->semaphore_signaled && impl->data_signaled) {
            impl->semaphore_signaled = impl->data_signaled = false;
            u16 slot = teakra.RecvData(2);
            u16 side = slot % 2;
            u16 pipe = slot / 2;
            ASSERT(pipe < 16);
            if (side != static_cast<u16>(PipeDirection::DSPtoCPU))
                return;
            if (pipe == 0) {
                // pipe 0 is for debug. 3DS automatically drains this pipe and discards the data
                impl->QueueInterrupt(Service::DSP::InterruptType::Pipe, DspPipe::Debug);
            } else {
                Signal(Service::DSP::InterruptType::Pipe, static_cast<DspPipe>(pipe));
            }
        }
    };

    impl->teakra.SetRecvDataHandler(2, [ProcessPipeEvent]() { ProcessPipeEvent(true); });
    impl->teakra.SetSemaphoreHandler([ProcessPipeEvent]() { ProcessPipeEvent(false); });
}

void DspLle::LoadComponent(std::span<const u8> buffer) {
    // The dsp module fills the component's special segment with the 3D filters (surround
    // calibration) from the config, or with zeros when it cannot read them.
    std::array<u8, 0x214> filters{};
    if (auto cfg = Service::CFG::GetModule(system)) {
        filters = cfg->Get3dFilters();
    }
    loaded_component.assign(buffer.begin(), buffer.end());
    impl->LoadComponent(buffer, filters);
}

void DspLle::UnloadComponent() {
    loaded_component.clear();
    impl->UnloadComponent();
}

std::optional<std::vector<DspLle::Relocation>> DspLle::TakeOverFromHle(
    std::span<const u8> component, bool aac_decoder, u16 frame_semaphore) {
    // In DSP words: the regions are 0x10000 apart, and HLE has each at 0x8000.
    constexpr u32 RegionStride = 0x10000;
    constexpr u32 RegionStart = 0x8000;
    constexpr u32 RegionEnd = 0xC000;
    constexpr std::size_t RegionBytes = (RegionEnd - RegionStart) * 2;
    const auto region_data = [this](u32 region, u32 address) {
        return impl->GetDspDataPointer((address + region * RegionStride) * 2);
    };

    // Loading the component clears the memory, which HLE needs back if the DSP does not start.
    u8* const memory = impl->teakra.GetDspMemory();
    const std::vector<u8> hle_memory(memory, memory + Teakra::DspMemorySize);
    const auto restore = [&] {
        std::memcpy(memory, hle_memory.data(), hle_memory.size());
        return std::nullopt;
    };
    std::array<std::vector<u8>, 2> hle_regions;
    for (u32 region = 0; region < 2; ++region) {
        const u8* data = region_data(region, RegionStart);
        hle_regions[region].assign(data, data + RegionBytes);
    }

    impl->replaying = true;
    impl->takeover_samples = 0;
    SCOPE_EXIT({ impl->replaying = false; });
    LoadComponent(component);
    const auto addresses = impl->ReplayInitialize();
    if (!addresses || addresses->size() != HLE::struct_locations.size()) {
        LOG_ERROR(Audio_DSP, "The DSP did not give the addresses of its structures");
        return restore();
    }
    if (aac_decoder && !impl->ReplayAacDecoderInit()) {
        LOG_WARNING(Audio_DSP, "The DSP did not initialize the AAC decoder");
    }
    // The application wrote last the region with the later frame counter.
    std::array<u16, 2> counters;
    for (u32 region = 0; region < 2; ++region) {
        std::memcpy(&counters[region],
                    hle_regions[region].data() +
                        (HLE::struct_locations[0].address - RegionStart) * 2,
                    sizeof(u16));
    }
    const u16 newest = static_cast<s16>(counters[0] - counters[1]) > 0 ? counters[0] : counters[1];
    impl->ReplayFrameCounter(static_cast<u16>(newest - 1), frame_semaphore);

    std::vector<Relocation> relocations;
    for (std::size_t i = 0; i < addresses->size(); ++i) {
        const u16 from = HLE::struct_locations[i].address;
        const u16 to = (*addresses)[i];
        if (to < RegionStart || to >= RegionEnd) {
            LOG_ERROR(Audio_DSP, "The DSP has structure {} at 0x{:04X}", i, to);
            return restore();
        }
        // The firmware may have a structure smaller than HLE's, it ends where the next begins.
        u32 end = std::min<u32>(to + HLE::struct_locations[i].size, RegionEnd);
        for (const u16 other : *addresses) {
            if (other > to) {
                end = std::min<u32>(end, other);
            }
        }
        relocations.push_back(
            {from, to, static_cast<u16>(end - to), HLE::struct_locations[i].element});
    }
    for (u32 region = 0; region < 2; ++region) {
        for (const auto& r : relocations) {
            std::memcpy(region_data(region, r.to),
                        hle_regions[region].data() + (r.from - RegionStart) * 2, r.size * 2);
        }
    }
    return relocations;
}

template <class Archive>
void DspLle::serialize(Archive& ar, const unsigned int) {
    ar& boost::serialization::base_object<DspInterface>(*this);
    impl->serialize(ar);
}
SERIALIZE_IMPL(DspLle)

DspLle::DspLle(Core::System& system, bool multithread, bool use_jit)
    : DspLle(system, system.Memory(), system.CoreTiming(), multithread, use_jit) {}

DspLle::DspLle(Core::System& system, Memory::MemorySystem& memory, Core::Timing& timing,
               bool multithread, bool use_jit)
    : DspInterface(system), system(system),
      impl(std::make_unique<Impl>(timing, memory, multithread, use_jit)) {
    if (use_jit && !IsJitSupported()) {
        LOG_WARNING(Audio_DSP, "The DSP JIT is not supported on this host, using the interpreter");
    }
    Teakra::AHBMCallback ahbm;
    ahbm.read8 = [&memory](u32 address) -> u8 {
        return *memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR);
    };
    ahbm.write8 = [this, &memory](u32 address, u8 value) {
        if (impl->replaying) {
            return;
        }
        *memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR) = value;
    };
    ahbm.read16 = [&memory](u32 address) -> u16 {
        u16 value;
        std::memcpy(&value, memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR), sizeof(u16));
        return value;
    };
    ahbm.write16 = [this, &memory](u32 address, u16 value) {
        if (impl->replaying) {
            return;
        }
        std::memcpy(memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR), &value, sizeof(u16));
    };
    ahbm.read32 = [&memory](u32 address) -> u32 {
        u32 value;
        std::memcpy(&value, memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR), sizeof(u32));
        return value;
    };
    ahbm.write32 = [this, &memory](u32 address, u32 value) {
        if (impl->replaying) {
            return;
        }
        std::memcpy(memory.GetFCRAMPointer(address - Memory::FCRAM_PADDR), &value, sizeof(u32));
    };
    impl->teakra.SetAHBMCallback(ahbm);
    impl->teakra.SetAudioCallback(
        [this](std::array<s16, 2> sample) { OutputSample(impl->ShapeTakeOver(sample)); });
}
DspLle::~DspLle() = default;

bool DspLle::IsJitSupported() {
    return Teakra::Teakra::IsJitSupported();
}

} // namespace AudioCore
