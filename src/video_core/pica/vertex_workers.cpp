// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <cstdlib>
#include <thread>
#include <fmt/format.h>
#include "common/thread.h"
#include "video_core/pica/vertex_workers.h"

namespace Pica {

u32 VertexWorkers::DefaultCount() {
    if (const char* count = std::getenv("AZAHAR_VS_THREADS")) {
        return static_cast<u32>(std::strtoul(count, nullptr, 10));
    }
    const u32 cores = std::thread::hardware_concurrency();
    return cores > 3 ? std::min(cores - 3, 3u) : 0;
}

VertexWorkers::VertexWorkers(u32 count) {
    for (u32 i = 0; i < count; ++i) {
        threads.emplace_back([this, i](std::stop_token stop) {
            Common::SetCurrentThreadName(fmt::format("VertexWorker{}", i).c_str());
            Loop(stop);
        });
    }
}

VertexWorkers::~VertexWorkers() {
    for (auto& thread : threads) {
        thread.request_stop();
    }
    wake.notify_all();
}

bool VertexWorkers::RunParts(u64 gen, const Job& current) {
    bool ran = false;
    u64 t = ticket.load(std::memory_order_acquire);
    while ((t >> 32) == (gen & 0xFFFFFFFF) && static_cast<u32>(t) < current.parts) {
        if (!ticket.compare_exchange_weak(t, t + 1, std::memory_order_acq_rel)) {
            continue;
        }
        const u32 begin = static_cast<u32>(t) * current.part_size;
        (*current.task)(begin, std::min(begin + current.part_size, current.size));
        parts_done.fetch_add(1, std::memory_order_release);
        ran = true;
        t = ticket.load(std::memory_order_acquire);
    }
    return ran;
}

void VertexWorkers::Loop(std::stop_token stop) {
    u64 seen = 0;
    while (!stop.stop_requested()) {
        Job current;
        {
            std::unique_lock lock{mutex};
            Common::CondvarWait(wake, lock, stop, [&] { return generation != seen; });
            if (stop.stop_requested()) {
                return;
            }
            seen = generation;
            current = job;
        }
        RunParts(seen, current);
    }
}

void VertexWorkers::Run(u32 size, u32 part_size, const Task& task) {
    const u32 parts = (size + part_size - 1) / part_size;
    if (threads.empty() || parts < 2) {
        task(0, size);
        return;
    }
    const Job current{&task, size, part_size, parts};
    u64 gen;
    {
        std::scoped_lock lock{mutex};
        job = current;
        gen = ++generation;
        parts_done.store(0, std::memory_order_relaxed);
        ticket.store((gen & 0xFFFFFFFF) << 32, std::memory_order_release);
    }
    wake.notify_all();
    RunParts(gen, current);
    while (parts_done.load(std::memory_order_acquire) != parts) {
        std::this_thread::yield();
    }
}

} // namespace Pica
