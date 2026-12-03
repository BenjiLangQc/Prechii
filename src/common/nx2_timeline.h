// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdlib>

#include "common/common_types.h"

// EDEN_NX2_TIMELINE=<dir>: once <dir>/timeline.now exists, every thread records what it does
// for about half a second (the GPU threads' profile zones, drains and lends by site, which guest
// thread runs on each core, presents and Vulkan submissions), then <dir>/timeline-<n>.json is
// written in the Chrome trace format, so one frame can be followed across the threads. The GPU
// threads' zones need EDEN_NX2_GPU_PROFILE=1. The file holds no game data.
namespace Common::Nx2Timeline {

inline const bool g_enabled = std::getenv("EDEN_NX2_TIMELINE") != nullptr;
inline std::atomic<bool> g_recording{false};

[[nodiscard]] inline bool Recording() {
    return g_recording.load(std::memory_order_relaxed);
}

/// The time stamp counter (converted to time when the file is written), or nanoseconds.
[[nodiscard]] u64 Ticks();

/// A slice on the calling thread, from `begin` to `end` (Ticks). `name` must outlive the
/// recording (a literal or a static table entry); `arg` shows as its argument.
void Slice(const char* name, u64 begin, u64 end, u64 arg = 0);
/// An instant on the calling thread.
void Instant(const char* name, u64 arg = 0);
/// The guest scheduler on core `core`, switching away from guest thread `thread_id`: a slice of
/// that thread's run since the core's previous switch.
void CoreSwitch(u32 core, u64 thread_id);

/// Starts and ends recordings (cheap when EDEN_NX2_TIMELINE is unset); call it now and then.
void Poll();

} // namespace Common::Nx2Timeline
