// Copyright 2018-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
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
#include "core/memory.h"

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
        // A replay runs the DSP on this thread, and what it raises is not for the application.
        if (multithread && !replaying) {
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
        if (!replaying) {
            DeliverInterrupts();
        }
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

    void LoadComponent(std::span<const u8> buffer, std::span<const u8> special_segment,
                       bool schedule = true) {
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

        if (schedule) {
            core_timing.ScheduleEvent(TeakraSlice, teakra_slice_event, 0);
        }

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

    // All the DSP is at a moment, to go back to it after running the DSP for a replay.
    struct Snapshot {
        std::vector<u8> memory;
        std::vector<u8> teakra_state;
        bool loaded;
        u16 pipe_base_waddr;
        bool semaphore_signaled;
        bool data_signaled;
        std::deque<HostWrite> host_writes;
        std::array<bool, 3> index_data_pending;
        u64 last_arrival;
        u64 dsp_cycles;
        u64 step_end;
        u64 sync_cycles;
        s64 sync_ticks;
        std::deque<PendingInterrupt> pending_interrupts;

        u16 Word(u32 address) const {
            u16 value;
            std::memcpy(&value, memory.data() + DspDataOffset + address * 2, sizeof(u16));
            return value;
        }
    };

    Snapshot TakeSnapshot() {
        const u8* memory = teakra.GetDspMemory();
        std::lock_guard host_lock(host_mutex);
        std::lock_guard interrupt_lock(interrupt_mutex);
        return Snapshot{
            .memory = std::vector<u8>(memory, memory + Teakra::DspMemorySize),
            .teakra_state = teakra.SaveState(),
            .loaded = loaded,
            .pipe_base_waddr = pipe_base_waddr,
            .semaphore_signaled = semaphore_signaled,
            .data_signaled = data_signaled,
            .host_writes = host_writes,
            .index_data_pending = index_data_pending,
            .last_arrival = last_arrival,
            .dsp_cycles = dsp_cycles,
            .step_end = step_end,
            .sync_cycles = sync_cycles,
            .sync_ticks = sync_ticks,
            .pending_interrupts = pending_interrupts,
        };
    }

    void RestoreSnapshot(const Snapshot& snapshot) {
        const bool state_loaded = teakra.LoadState(snapshot.teakra_state);
        ASSERT(state_loaded);
        std::memcpy(teakra.GetDspMemory(), snapshot.memory.data(), snapshot.memory.size());
        std::lock_guard host_lock(host_mutex);
        std::lock_guard interrupt_lock(interrupt_mutex);
        loaded = snapshot.loaded;
        pipe_base_waddr = snapshot.pipe_base_waddr;
        semaphore_signaled = snapshot.semaphore_signaled;
        data_signaled = snapshot.data_signaled;
        host_writes = snapshot.host_writes;
        index_data_pending = snapshot.index_data_pending;
        last_arrival = snapshot.last_arrival;
        dsp_cycles = snapshot.dsp_cycles;
        step_end = snapshot.step_end;
        sync_cycles = snapshot.sync_cycles;
        sync_ticks = snapshot.sync_ticks;
        pending_interrupts = snapshot.pending_interrupts;
    }

    static constexpr u32 RegionStride = 0x10000;
    static constexpr int FrameSlices = 64;

    // Has the firmware take the application's frame `counter`, which is in region counter % 2.
    void RunFrame(u32 frame_counter_address, u16 counter, u16 semaphore) {
        std::memcpy(GetDspDataPointer((frame_counter_address + (counter % 2) * RegionStride) * 2),
                    &counter, sizeof(u16));
        SetSemaphore(semaphore);
        for (int i = 0; i < FrameSlices; ++i) {
            RunTeakraSlice();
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

void DspLle::LoadComponent(std::span<const u8> buffer, std::span<const u8, 0x214> filters) {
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
    std::array<u8, 0x214> filters{};
    if (auto cfg = Service::CFG::GetModule(system)) {
        filters = cfg->Get3dFilters();
    }
    LoadComponent(component, filters);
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

std::optional<std::pair<DspFirmwareState, std::vector<DspLle::Relocation>>> DspLle::HandOverToHle(
    std::span<const u8> component, u16 frame_semaphore) {
    using Configuration = HLE::SourceConfiguration::Configuration;
    using DspConfiguration = HLE::DspConfiguration;
    constexpr u32 RegionStride = Impl::RegionStride;
    constexpr u32 RegionStart = 0x8000;
    constexpr u32 RegionEnd = 0xC000;
    constexpr u32 DataWords = 0x20000;
    DspFirmwareState state;
    if (!impl->loaded) {
        return std::make_pair(std::move(state), std::vector<Relocation>{});
    }
    if (component.empty()) {
        return std::nullopt;
    }

    const auto began = std::chrono::steady_clock::now();
    impl->StopTeakraThread();
    impl->replaying = true;
    SCOPE_EXIT({ impl->replaying = false; });
    const Impl::Snapshot start = impl->TakeSnapshot();
    SCOPE_EXIT({ impl->RestoreSnapshot(start); });

    // The firmware tells where its structures are when it is initialized, which is replayed on the
    // component and undone.
    std::array<u8, 0x214> filters{};
    if (auto cfg = Service::CFG::GetModule(system)) {
        filters = cfg->Get3dFilters();
    }
    impl->loaded = false;
    impl->LoadComponent(component, filters, false);
    const auto addresses = impl->ReplayInitialize();
    impl->RestoreSnapshot(start);
    if (!addresses || addresses->size() != HLE::struct_locations.size()) {
        LOG_ERROR(Audio_DSP, "The DSP did not give the addresses of its structures");
        return std::nullopt;
    }
    std::vector<Relocation> relocations;
    for (std::size_t i = 0; i < addresses->size(); ++i) {
        const u16 from = (*addresses)[i];
        if (from < RegionStart || from >= RegionEnd) {
            LOG_ERROR(Audio_DSP, "The DSP has structure {} at 0x{:04X}", i, from);
            return std::nullopt;
        }
        u32 end = std::min<u32>(from + HLE::struct_locations[i].size, RegionEnd);
        for (const u16 other : *addresses) {
            if (other > from) {
                end = std::min<u32>(end, other);
            }
        }
        relocations.push_back({from, HLE::struct_locations[i].address, static_cast<u16>(end - from),
                               HLE::struct_locations[i].element});
    }
    const u32 counter_address = relocations[0].from;
    const u32 configurations = relocations[1].from;
    const u32 statuses = relocations[2].from;
    const u32 dsp_configuration = relocations[4].from;

    const u16 first = start.Word(counter_address);
    const u16 second = start.Word(counter_address + RegionStride);
    const u16 newest = static_cast<s16>(first - second) > 0 ? first : second;
    const u16 next = static_cast<u16>(newest + 1);
    const u32 newest_region = newest % 2;

    const auto word = [this](u32 address) {
        u16 value;
        std::memcpy(&value, impl->GetDspDataPointer(address * 2), sizeof(u16));
        return value;
    };
    const auto set_word = [this](u32 address, u16 value) {
        std::memcpy(impl->GetDspDataPointer(address * 2), &value, sizeof(u16));
    };
    // The words the firmware keeps for itself, all but the shared structures
    std::vector<bool> shared(DataWords, false);
    for (u32 region = 0; region < 2; ++region) {
        for (const auto& r : relocations) {
            std::fill_n(shared.begin() + region * RegionStride + r.from, r.size, true);
        }
    }
    const auto own_words = [&] {
        std::vector<u16> words;
        words.reserve(DataWords);
        for (u32 address = 0; address < DataWords; ++address) {
            if (!shared[address]) {
                words.push_back(word(address));
            }
        }
        return words;
    };
    // The firmware takes its next frame from the region it did not read last, the application's
    // next frame or its newest one when the firmware has not taken that yet.
    const auto run_frame = [&](const std::function<void()>& write) {
        impl->RestoreSnapshot(start);
        set_word(counter_address + (next % 2) * RegionStride, next);
        write();
        impl->SetSemaphore(frame_semaphore);
        for (int i = 0; i < Impl::FrameSlices; ++i) {
            impl->RunTeakraSlice();
        }
        return own_words();
    };

    // Which region that is: a source's sync count, different in each region, comes back in the
    // status of the one read.
    using C = Configuration;
    constexpr u32 ConfigurationWords = sizeof(C) / 2;
    constexpr u32 StatusWords = sizeof(HLE::SourceStatus::Status) / 2;
    constexpr u32 MarkedSource = HLE::num_sources - 1;
    constexpr std::array<u16, 2> Marks{0xA5C3, 0x5A3C};
    const u32 marked = configurations + MarkedSource * ConfigurationWords;
    const u32 marked_sync = marked + static_cast<u32>(offsetof(C, sync_count) / 2);
    const u32 marked_status = statuses + MarkedSource * StatusWords +
                              static_cast<u32>(offsetof(HLE::SourceStatus::Status, sync_count) / 2);
    std::optional<u32> read_region;
    run_frame([&] {
        for (u32 region = 0; region < 2; ++region) {
            set_word(marked_sync + region * RegionStride, Marks[region]);
            const u32 flags = marked + region * RegionStride + 1;
            set_word(flags,
                     word(flags) | static_cast<u16>(decltype(C::sync_count_dirty)::mask >> 16));
        }
    });
    for (u32 region = 0; region < 2 && !read_region; ++region) {
        const u16 sync = word(marked_status + region * RegionStride);
        for (u32 mark = 0; mark < 2; ++mark) {
            if (sync == Marks[mark]) {
                read_region = mark;
            }
        }
    }
    const u32 next_region = read_region.value_or(next % 2);
    const std::vector<u16> baseline = run_frame([] {});

    // A setting: its words, and its dirty flags in a 32-bit word, both from region 0's address.
    // Some settings have a second word of flags, all set.
    struct Setting {
        u32 address;
        u32 words;
        u32 dirty_address;
        u32 dirty_mask;
        u32 flags_address = 0;
        u16 flags = 0;
    };
    const auto offset = [](std::size_t bytes) { return static_cast<u32>(bytes / 2); };
    constexpr u32 DelayWords = sizeof(DspConfiguration::DelayEffect) / 2;
    constexpr u32 ReverbWords = sizeof(DspConfiguration::ReverbEffect) / 2;
    std::vector<std::vector<Setting>> owners;
    for (u32 i = 0; i < HLE::num_sources; ++i) {
        const u32 base = configurations + i * ConfigurationWords;
        const u32 gain = base + offset(offsetof(C, gain));
        owners.push_back({
            {gain, 8, base, decltype(C::gain_0_dirty)::mask},
            {gain + 8, 8, base, decltype(C::gain_1_dirty)::mask},
            {gain + 16, 8, base, decltype(C::gain_2_dirty)::mask},
            {base + offset(offsetof(C, rate_multiplier)), 2, base,
             decltype(C::rate_multiplier_dirty)::mask},
            {base + offset(offsetof(C, interpolation_mode)), 1, base,
             decltype(C::interpolation_dirty)::mask},
            {base + offset(offsetof(C, filters_enabled)), 1, base,
             decltype(C::filters_enabled_dirty)::mask},
            {base + offset(offsetof(C, simple_filter)), 2, base,
             decltype(C::simple_filter_dirty)::mask},
            {base + offset(offsetof(C, biquad_filter)), 5, base,
             decltype(C::biquad_filter_dirty)::mask},
        });
    }
    {
        using D = DspConfiguration;
        const u32 base = dsp_configuration;
        const u32 delay = base + offset(offsetof(D, delay_effect));
        const u32 reverb = base + offset(offsetof(D, reverb_effect));
        owners.push_back({
            {delay + 1, DelayWords - 1, base, decltype(D::delay_effect_0_dirty)::mask, delay, 0x7},
            {delay + DelayWords + 1, DelayWords - 1, base, decltype(D::delay_effect_1_dirty)::mask,
             delay + DelayWords, 0x7},
            {reverb + 1, ReverbWords - 1, base, decltype(D::reverb_effect_0_dirty)::mask, reverb,
             0x7},
            {reverb + ReverbWords + 1, ReverbWords - 1, base,
             decltype(D::reverb_effect_1_dirty)::mask, reverb + ReverbWords, 0x7},
        });
    }

    // The current settings start as the region the application wrote last, and take the other
    // region's value where the firmware has that one.
    std::vector<u16> resolved(RegionEnd - RegionStart);
    for (u32 address = RegionStart; address < RegionEnd; ++address) {
        resolved[address - RegionStart] = start.Word(address + newest_region * RegionStride);
    }
    const auto value = [&](const Setting& setting, u32 region) {
        std::vector<u16> words(setting.words);
        for (u32 k = 0; k < setting.words; ++k) {
            words[k] = start.Word(setting.address + region * RegionStride + k);
        }
        return words;
    };
    const auto choose = [&](const Setting& setting, u32 region) {
        const auto words = value(setting, region);
        std::copy(words.begin(), words.end(), resolved.begin() + (setting.address - RegionStart));
    };
    const auto dirty = [&](const Setting& setting, u32 region) {
        const u32 address = setting.dirty_address + region * RegionStride;
        const u32 flags = start.Word(address) | (static_cast<u32>(start.Word(address + 1)) << 16);
        return (flags & setting.dirty_mask) != 0;
    };
    const auto write = [&](const Setting& setting, u32 region) {
        const auto words = value(setting, region);
        const u32 to = setting.address + next_region * RegionStride;
        for (u32 k = 0; k < setting.words; ++k) {
            set_word(to + k, words[k]);
        }
        const u32 flags = setting.dirty_address + next_region * RegionStride;
        set_word(flags, word(flags) | static_cast<u16>(setting.dirty_mask));
        set_word(flags + 1, word(flags + 1) | static_cast<u16>(setting.dirty_mask >> 16));
        if (setting.flags_address) {
            const u32 more = setting.flags_address + next_region * RegionStride;
            set_word(more, word(more) | setting.flags);
        }
    };
    std::size_t asked = 0;
    std::size_t guessed = 0;
    const auto differences = [&](const std::vector<const Setting*>& settings, u32 region) {
        ++asked;
        const auto words = run_frame([&] {
            for (const Setting* setting : settings) {
                write(*setting, region);
            }
        });
        std::size_t count = 0;
        for (std::size_t i = 0; i < words.size(); ++i) {
            count += words[i] != baseline[i];
        }
        return count;
    };
    const u32 other_region = 1 - newest_region;
    for (const auto& settings : owners) {
        std::vector<const Setting*> open;
        for (const auto& setting : settings) {
            if (value(setting, 0) == value(setting, 1)) {
                continue;
            }
            // A value the firmware has not taken yet is the current one.
            if (dirty(setting, newest_region) || dirty(setting, other_region)) {
                choose(setting, dirty(setting, newest_region) ? newest_region : other_region);
                continue;
            }
            open.push_back(&setting);
        }
        if (open.empty()) {
            continue;
        }
        if (!read_region) {
            guessed += open.size();
            continue;
        }
        // Any write with its dirty flag changes a few words of what the firmware keeps, a value
        // other than the one it has changes more.
        for (const Setting* setting : open) {
            const std::size_t newest_changes = differences({setting}, newest_region);
            const std::size_t other_changes = differences({setting}, other_region);
            if (other_changes < newest_changes) {
                choose(*setting, other_region);
            }
            guessed += other_changes == newest_changes;
        }
    }
    LOG_INFO(Audio_DSP,
             "Asked the DSP {} times for settings the regions differ on, {} guessed, in {} ms",
             asked, guessed,
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - began)
                 .count());

    const auto read = [&](u32 address, void* out, std::size_t bytes) {
        std::memcpy(out, resolved.data() + (address - RegionStart), bytes);
    };
    for (u32 i = 0; i < HLE::num_sources; ++i) {
        read(configurations + i * ConfigurationWords, &state.configurations[i],
             sizeof(Configuration));
    }
    read(dsp_configuration, &state.dsp_configuration, sizeof(DspConfiguration));

    // On sleep the firmware plays its next frame and writes its state block over region 0 from
    // dsp_status on.
    const u32 dsp_status = relocations[5].from;
    constexpr u32 SleepWords = sizeof(HLE::DspSleepState) / 2;
    if (dsp_status + SleepWords > RegionEnd) {
        LOG_ERROR(Audio_DSP, "The DSP has its status at 0x{:04X}", dsp_status);
        return std::nullopt;
    }
    impl->RestoreSnapshot(start);
    constexpr u16 ApplicationSemaphore = 0x4000;
    const std::array<u8, 4> sleep{3, 0, 0, 0};
    impl->WritePipe(static_cast<u8>(DspPipe::Audio), sleep);
    impl->SetSemaphore(ApplicationSemaphore);
    // It sets reply register 0 once it sleeps.
    while (impl->teakra.RecvDataIsReady(0)) {
        impl->teakra.RecvData(0);
    }
    int slept_frames = -1;
    for (int frame = 0; frame < 6 && slept_frames < 0; ++frame) {
        impl->SetSemaphore(frame_semaphore);
        for (int i = 0; i < Impl::FrameSlices && slept_frames < 0; ++i) {
            impl->RunTeakraSlice();
            if (impl->teakra.RecvDataIsReady(0) && impl->teakra.RecvData(0) == 1) {
                slept_frames = frame + 1;
            }
        }
    }
    if (slept_frames < 0) {
        LOG_ERROR(Audio_DSP, "The DSP did not sleep when asked to");
        return std::nullopt;
    }
    // Older firmware keeps one length in a source's record, not two. The records start with the
    // addresses of the firmware's own structures for each source, a fixed step apart.
    constexpr u32 RecordWords = sizeof(HLE::SourceSleepRecord) / 2;
    constexpr u32 LengthWord = static_cast<u32>(offsetof(HLE::SourceSleepRecord, length) / 2);
    const auto records_of = [&](u32 record_words) {
        for (u32 k = 0; k < 2; ++k) {
            const u16 step = word(dsp_status + record_words + k) - word(dsp_status + k);
            for (u32 i = 2; i < HLE::num_sources; ++i) {
                if (step == 0 || static_cast<u16>(word(dsp_status + i * record_words + k) -
                                                  word(dsp_status + (i - 1) * record_words + k)) !=
                                     step) {
                    return false;
                }
            }
        }
        return true;
    };
    std::optional<u32> record_words;
    for (const u32 words : {RecordWords, RecordWords - 2}) {
        if (!record_words && records_of(words)) {
            record_words = words;
        }
    }
    if (!record_words) {
        LOG_ERROR(Audio_DSP, "The DSP wrote a state block of an unknown layout");
        return std::nullopt;
    }
    std::vector<u16> block;
    block.reserve(SleepWords);
    for (u32 i = 0; i < HLE::num_sources; ++i) {
        const u32 record = dsp_status + i * *record_words;
        for (u32 k = 0; k < *record_words; ++k) {
            block.push_back(word(record + k));
            if (*record_words != RecordWords && k == LengthWord + 1) {
                block.push_back(word(record + LengthWord));
                block.push_back(word(record + LengthWord + 1));
            }
        }
    }
    for (u32 address = dsp_status + HLE::num_sources * *record_words; block.size() < SleepWords;
         ++address) {
        block.push_back(word(address));
    }
    std::memcpy(&state.sleep_state, block.data(), sizeof(state.sleep_state));
    LOG_INFO(Audio_DSP, "The DSP wrote its state {} frames after being asked to sleep, in {} ms",
             slept_frames,
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - began)
                 .count());

    state.started = true;
    for (u32 region = 0; region < 2; ++region) {
        state.regions[region].assign((RegionEnd - RegionStart) * 2, 0);
        for (const auto& r : relocations) {
            std::memcpy(state.regions[region].data() + (r.to - RegionStart) * 2,
                        start.memory.data() + Impl::DspDataOffset +
                            (r.from + region * RegionStride) * 2,
                        r.size * 2);
        }
    }
    return std::make_pair(std::move(state), std::move(relocations));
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
    impl->teakra.SetAudioCallback([this](std::array<s16, 2> sample) {
        // What a replay plays is not heard
        if (!impl->replaying) {
            OutputSample(impl->ShapeTakeOver(sample));
        }
    });
}
DspLle::~DspLle() = default;

bool DspLle::IsJitSupported() {
    return Teakra::Teakra::IsJitSupported();
}

} // namespace AudioCore
