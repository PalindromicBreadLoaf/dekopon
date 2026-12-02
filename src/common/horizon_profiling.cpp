// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef __SWITCH__

#include "common/horizon_profiling.h"

#include <switch.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>

namespace Common::HorizonProfiling {

namespace {

std::mutex g_thread_mutex;
std::array<ThreadInfo, kMaxThreads> g_threads;
std::size_t g_thread_count = 0;

std::atomic<std::uint32_t> g_perf_fps_bits{0};
std::atomic<std::uint32_t> g_perf_speed_bits{0};

std::array<std::atomic<const Counter*>, kMaxCounters> g_counters{};
std::atomic<std::size_t> g_counter_count{0};

bool IsAlive(Handle handle) {
    u64 id;
    return R_SUCCEEDED(svcGetThreadId(&id, handle));
}

} // namespace

void RegisterCurrentThread(const char* name) {
    Handle handle = threadGetCurHandle();
    if (handle == CUR_THREAD_HANDLE) {
        handle = envGetMainThreadHandle();
    }
    u64 thread_id = 0;
    if (R_FAILED(svcGetThreadId(&thread_id, handle))) {
        return;
    }

    MemoryInfo stack{};
    u32 page_info;
    const u8 local = 0;
    if (R_FAILED(svcQueryMemory(&stack, &page_info, reinterpret_cast<std::uintptr_t>(&local)))) {
        stack = {};
    }

    std::lock_guard lock(g_thread_mutex);

    auto* const end = g_threads.begin() + g_thread_count;
    auto* slot = std::find_if(g_threads.begin(), end,
                              [&](const ThreadInfo& info) { return info.handle == handle; });
    if (slot == end) {
        if (g_thread_count < g_threads.size()) {
            slot = &g_threads[g_thread_count++];
        } else {
            slot = std::find_if(g_threads.begin(), end,
                                [](const ThreadInfo& info) { return !IsAlive(info.handle); });
            if (slot == end) {
                return;
            }
        }
    }

    slot->handle = handle;
    slot->thread_id = thread_id;
    slot->stack_start = stack.addr;
    slot->stack_end = stack.addr + stack.size;
    std::memset(slot->name, 0, sizeof(slot->name));
    std::strncpy(slot->name, name ? name : "", sizeof(slot->name) - 1);
}

std::size_t SnapshotThreads(ThreadInfo* out, std::size_t capacity) {
    if (!out) {
        return 0;
    }
    std::lock_guard lock(g_thread_mutex);
    const std::size_t count = std::min(g_thread_count, capacity);
    std::copy_n(g_threads.begin(), count, out);
    return count;
}

void PublishPerf(const PerfSample& sample) {
    g_perf_fps_bits.store(std::bit_cast<std::uint32_t>(sample.fps), std::memory_order_relaxed);
    g_perf_speed_bits.store(std::bit_cast<std::uint32_t>(sample.speed), std::memory_order_relaxed);
}

std::atomic<std::uint32_t>* PerfFpsBits() {
    return &g_perf_fps_bits;
}

std::atomic<std::uint32_t>* PerfSpeedBits() {
    return &g_perf_speed_bits;
}

Counter::Counter(const char* name_) : name{name_} {
    const std::size_t index = g_counter_count.fetch_add(1, std::memory_order_relaxed);
    if (index < g_counters.size()) {
        g_counters[index].store(this, std::memory_order_release);
    }
}

std::size_t SnapshotCounters(const Counter** out, std::size_t capacity) {
    const std::size_t count =
        std::min({g_counter_count.load(std::memory_order_relaxed), g_counters.size(), capacity});
    std::size_t written = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (const Counter* counter = g_counters[i].load(std::memory_order_acquire)) {
            out[written++] = counter;
        }
    }
    return written;
}

} // namespace Common::HorizonProfiling

#endif // __SWITCH__
