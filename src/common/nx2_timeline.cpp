// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include "common/logging.h"
#include "common/nx2_timeline.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace Common::Nx2Timeline {
namespace {

struct Event {
    u64 begin;
    u64 end; ///< 0 for an instant
    const char* name;
    u64 arg;
};

/// One thread's events: only it writes, and it publishes the count it filled.
struct Buffer {
    static constexpr size_t Capacity = size_t{1} << 20;
    std::unique_ptr<Event[]> events{std::make_unique<Event[]>(Capacity)};
    std::atomic<size_t> count{};
    u64 generation{};
    u64 os_id{};
    std::string name;
    std::atomic<size_t> dropped{};
};

std::mutex g_buffers_mutex;
std::vector<Buffer*> g_buffers; // Never freed: a thread's buffer outlives it
std::atomic<u64> g_generation{0};
thread_local Buffer* t_buffer{};

struct Core {
    std::atomic<u64> since{};
};
std::array<Core, 8> g_cores;
std::array<Buffer*, 8> g_core_buffers{};

std::string ThreadName() {
#ifdef _WIN32
    PWSTR description = nullptr;
    std::string name;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &description)) && description) {
        for (const wchar_t* c = description; *c != 0; ++c) {
            name.push_back(*c < 128 ? static_cast<char>(*c) : '?');
        }
        LocalFree(description);
    }
    return name;
#else
    char name[64]{};
    pthread_getname_np(pthread_self(), name, sizeof(name));
    return name;
#endif
}

u64 OsThreadId() {
#ifdef _WIN32
    return GetCurrentThreadId();
#else
    return static_cast<u64>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

Buffer* NewBuffer(std::string name, u64 os_id) {
    auto* buffer = new Buffer;
    buffer->name = std::move(name);
    buffer->os_id = os_id;
    std::scoped_lock lock{g_buffers_mutex};
    g_buffers.push_back(buffer);
    return buffer;
}

Buffer* ThisThread() {
    if (t_buffer == nullptr) {
        t_buffer = NewBuffer(ThreadName(), OsThreadId());
    }
    return t_buffer;
}

void Push(Buffer* buffer, const Event& event) {
    const u64 generation = g_generation.load(std::memory_order_relaxed);
    size_t count = buffer->count.load(std::memory_order_relaxed);
    if (buffer->generation != generation) {
        buffer->generation = generation;
        count = 0;
    }
    if (count >= Buffer::Capacity) {
        buffer->dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    buffer->events[count] = event;
    buffer->count.store(count + 1, std::memory_order_release);
}

const char* const g_dir = std::getenv("EDEN_NX2_TIMELINE");
std::atomic<bool> g_writing{false};
std::chrono::steady_clock::time_point g_stop_at;
u64 g_start_ticks{};
std::chrono::steady_clock::time_point g_start_time;
u32 g_files{};

void Write(u64 generation, u64 start_ticks, std::chrono::steady_clock::time_point start_time,
           u64 end_ticks, std::chrono::steady_clock::time_point end_time, u32 file) {
    const double ns_per_tick =
        static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end_time - start_time).count()) /
        static_cast<double>(end_ticks > start_ticks ? end_ticks - start_ticks : 1);
    const auto us = [&](u64 ticks) {
        return static_cast<double>(ticks > start_ticks ? ticks - start_ticks : 0) * ns_per_tick /
               1000.0;
    };
    const std::filesystem::path path =
        std::filesystem::path{g_dir} / fmt::format("timeline-{}.json", file);
    std::ofstream out{path, std::ios::trunc};
    out << "{\"traceEvents\":[\n";
    bool first = true;
    size_t total = 0;
    size_t dropped = 0;
    std::vector<Buffer*> buffers;
    {
        std::scoped_lock lock{g_buffers_mutex};
        buffers = g_buffers;
    }
    for (Buffer* buffer : buffers) {
        if (buffer->generation != generation) {
            continue;
        }
        const size_t count = buffer->count.load(std::memory_order_acquire);
        dropped += buffer->dropped.exchange(0, std::memory_order_relaxed);
        out << (first ? "" : ",\n")
            << fmt::format("{{\"ph\":\"M\",\"pid\":1,\"tid\":{},\"name\":\"thread_name\","
                           "\"args\":{{\"name\":\"{}\"}}}}",
                           buffer->os_id, buffer->name.empty() ? "thread" : buffer->name);
        first = false;
        for (size_t i = 0; i < count; ++i) {
            const Event& event = buffer->events[i];
            if (event.end == 0) {
                out << fmt::format(",\n{{\"ph\":\"i\",\"s\":\"t\",\"pid\":1,\"tid\":{},\"name\":"
                                   "\"{}\",\"ts\":{:.3f},\"args\":{{\"v\":{}}}}}",
                                   buffer->os_id, event.name, us(event.begin), event.arg);
            } else {
                out << fmt::format(",\n{{\"ph\":\"X\",\"pid\":1,\"tid\":{},\"name\":\"{}\","
                                   "\"ts\":{:.3f},\"dur\":{:.3f},\"args\":{{\"v\":{}}}}}",
                                   buffer->os_id, event.name, us(event.begin),
                                   us(event.end) - us(event.begin), event.arg);
            }
        }
        total += count;
    }
    out << "\n]}\n";
    LOG_INFO(Common, "EDEN_NX2_TIMELINE: {} events written to {} ({} dropped, buffers full)",
             total, path.string(), dropped);
}

} // Anonymous namespace

u64 Ticks() {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    return __rdtsc();
#elif defined(__x86_64__) || defined(__i386__)
    return __rdtsc();
#else
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
#endif
}

void Slice(const char* name, u64 begin, u64 end, u64 arg) {
    if (!Recording()) {
        return;
    }
    Push(ThisThread(), Event{begin, end == 0 ? 1 : end, name, arg});
}

void Instant(const char* name, u64 arg) {
    if (!Recording()) {
        return;
    }
    Push(ThisThread(), Event{Ticks(), 0, name, arg});
}

void CoreSwitch(u32 core, u64 thread_id) {
    if (core >= g_cores.size()) {
        return;
    }
    const u64 now = Ticks();
    const u64 since = g_cores[core].since.exchange(now, std::memory_order_relaxed);
    if (!Recording() || since == 0) {
        return;
    }
    if (g_core_buffers[core] == nullptr) {
        g_core_buffers[core] = NewBuffer(fmt::format("guest core {}", core), 1000 + core);
    }
    Push(g_core_buffers[core], Event{since, now, "guest thread", thread_id});
}

void Poll() {
    if (g_dir == nullptr) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (Recording()) {
        if (now < g_stop_at) {
            return;
        }
        g_recording.store(false, std::memory_order_relaxed);
        const u64 generation = g_generation.load(std::memory_order_relaxed);
        const u64 end_ticks = Ticks();
        const u32 file = g_files++;
        // Late pushes of this generation finish while the writer waits.
        std::thread{[generation, start_ticks = g_start_ticks, start_time = g_start_time,
                     end_ticks, end_time = now, file] {
            std::this_thread::sleep_for(std::chrono::milliseconds{50});
            Write(generation, start_ticks, start_time, end_ticks, end_time, file);
            g_writing.store(false, std::memory_order_release);
        }}.detach();
        return;
    }
    if (g_writing.load(std::memory_order_acquire)) {
        return;
    }
    static auto next_check = now;
    if (now < next_check) {
        return;
    }
    next_check = now + std::chrono::milliseconds{250};
    std::error_code error;
    const std::filesystem::path trigger = std::filesystem::path{g_dir} / "timeline.now";
    if (!std::filesystem::exists(trigger, error)) {
        return;
    }
    std::filesystem::remove(trigger, error);
    g_writing.store(true, std::memory_order_release);
    g_generation.fetch_add(1, std::memory_order_relaxed);
    g_start_ticks = Ticks();
    g_start_time = std::chrono::steady_clock::now();
    g_stop_at = g_start_time + std::chrono::milliseconds{500};
    g_recording.store(true, std::memory_order_relaxed);
    LOG_INFO(Common, "EDEN_NX2_TIMELINE: recording 500 ms");
}

} // namespace Common::Nx2Timeline
