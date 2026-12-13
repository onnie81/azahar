// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <vector>
#include "common/common_types.h"
#include "common/polyfill_thread.h"

namespace Pica {

/// Threads that take parts of a batch of vertices while the calling thread takes parts too.
class VertexWorkers {
public:
    using Task = std::function<void(u32 begin, u32 end)>;

    /// AZAHAR_VS_THREADS sets the count; otherwise one per core beyond three, at most three.
    static u32 DefaultCount();

    explicit VertexWorkers(u32 count);
    ~VertexWorkers();

    u32 Count() const {
        return static_cast<u32>(threads.size());
    }

    /// Runs task over [0, size) in parts of part_size and returns when every part has run.
    void Run(u32 size, u32 part_size, const Task& task);

private:
    struct Job {
        const Task* task{};
        u32 size{};
        u32 part_size{};
        u32 parts{};
    };

    void Loop(std::stop_token stop);
    bool RunParts(u64 generation, const Job& current);

    std::mutex mutex;
    std::condition_variable_any wake;
    Job job;
    u64 generation = 0;
    // The generation in the high half and the next part in the low half, so a worker late for a
    // job can never take a part of the next one.
    std::atomic<u64> ticket{0};
    std::atomic<u32> parts_done{0};
    std::vector<std::jthread> threads;
};

} // namespace Pica
