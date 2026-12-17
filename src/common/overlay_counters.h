// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <chrono>
#include "common/common_types.h"

namespace OverlayCounters {
inline std::atomic<u64> frame_wait_us{0};
inline std::atomic<u64> worker_wait_us{0};
inline std::atomic<u64> acquire_us{0};
inline std::atomic<u64> present_us{0};
inline std::atomic<u64> present_max_us{0};
inline std::atomic<u64> presents{0};
inline std::atomic<int> present_mode{-1};
inline std::atomic<u32> images{0};
inline std::atomic<u64> limit_us{0};
inline std::atomic<u64> ahead_us{0};
inline std::atomic<u64> guest_frames{0};

inline u64 Since(std::chrono::steady_clock::time_point start) {
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count());
}
} // namespace OverlayCounters
