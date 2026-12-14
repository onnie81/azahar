// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

struct APerformanceHintSession;

// Represents an ADPF hint session (APerformanceHint, Android 13 and later) over a set of threads.
class PerformanceHintSession {
public:
    PerformanceHintSession(std::chrono::nanoseconds target, std::vector<int32_t> threads);
    ~PerformanceHintSession();

    PerformanceHintSession(const PerformanceHintSession&) = delete;
    PerformanceHintSession& operator=(const PerformanceHintSession&) = delete;

    /// Reports the duration of the last frame's work, and the target duration for the next one.
    void ReportWork(std::chrono::nanoseconds actual, std::chrono::nanoseconds target);

    const std::vector<int32_t>& Threads() const {
        return threads;
    }

private:
    APerformanceHintSession* session{};
    std::chrono::nanoseconds current_target{};
    std::vector<int32_t> threads;
};
