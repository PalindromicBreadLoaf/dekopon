// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Bookkeeping the Switch sampling profiler needs from named threads.
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace Common::HorizonProfiling {

constexpr std::size_t kMaxThreads = 48;
constexpr std::size_t kMaxThreadName = 32;

struct ThreadInfo {
    std::uint32_t handle = 0;
    std::uint64_t thread_id = 0;
    std::uintptr_t stack_start = 0;
    std::uintptr_t stack_end = 0;
    char name[kMaxThreadName] = {};
};

void RegisterCurrentThread(const char* name);

std::size_t SnapshotThreads(ThreadInfo* out, std::size_t capacity);

struct PerfSample {
    float fps = 0.0f;
    float speed = 0.0f;
};

void PublishPerf(const PerfSample& sample);

std::atomic<std::uint32_t>* PerfFpsBits();
std::atomic<std::uint32_t>* PerfSpeedBits();

constexpr std::size_t kMaxCounters = 32;

/// A static-duration event tally.
class Counter {
public:
    explicit Counter(const char* name);

    void Add(std::uint64_t amount = 1) {
        value.fetch_add(amount, std::memory_order_relaxed);
    }

    const char* const name;
    std::atomic<std::uint64_t> value{0};
};

std::size_t SnapshotCounters(const Counter** out, std::size_t capacity);

} // namespace Common::HorizonProfiling
