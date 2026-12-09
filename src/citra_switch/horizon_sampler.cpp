// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#ifdef __SWITCH__

#include "citra_switch/horizon_sampler.h"

#include <switch.h>

#include "common/horizon_profiling.h"
#include "common/horizon_thread.h"


#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <malloc.h>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef __SWITCH2__
extern "C" char __start__[];
#else
extern "C" void _start();
#endif
extern "C" char __end__[];
extern "C" char* fake_heap_start;
extern "C" char* fake_heap_end;

#ifndef DEKOPON_VERSION
#define DEKOPON_VERSION "unknown"
#endif

namespace SwitchFrontend {

namespace {

using Common::HorizonProfiling::ThreadInfo;

constexpr u64 SAMPLE_PERIOD_NS = 2'000'000;
constexpr u64 BUCKET_NS = 500'000'000;
constexpr int PAUSE_RETRIES = 8;
constexpr u64 PAUSE_RETRY_NS = 1'000;
constexpr u64 MAX_CONSECUTIVE_FAILURES = 16;

constexpr s32 SAMPLER_PRIORITY = 0x20;

#ifdef DEKOPON_FRAME_POINTERS
constexpr bool FRAME_POINTERS = true;
#else
constexpr bool FRAME_POINTERS = false;
#endif

constexpr std::size_t MAX_THREADS = Common::HorizonProfiling::kMaxThreads;
constexpr std::size_t MAX_FRAMES = FRAME_POINTERS ? 12 : 1;
constexpr std::size_t MAX_SAMPLES = 384 * 1024;
constexpr std::size_t MIN_SAMPLES = 4 * 1024;

constexpr std::size_t MAX_LISTED_STACKS = 5000;
constexpr std::size_t MAX_LISTED_UNKNOWN = 12;

constexpr u64 NO_TICKS = std::numeric_limits<u64>::max();

struct Region {
    char name[16] = "";
    std::uintptr_t start = 0;
    std::uintptr_t end = 0;
};

struct Sample {
    u64 pc = 0;
    u64 lr = 0;
    std::array<u64, MAX_FRAMES> frames{};
    u16 svc = 0;
    u8 thread = 0;
    u8 depth = 0;
    bool blocked = false;
};

struct ThreadRecord {
    ThreadInfo info;
    bool gone = false;
    u64 failures = 0;
    u64 consecutive_failures = 0;
    s32 priority = -1;
    u64 affinity = 0;
    u64 first_ticks = NO_TICKS;
    u64 first_wall = 0;
    u64 last_ticks = NO_TICKS;
    u64 last_wall = 0;
};

struct Bucket {
    u64 wall_ticks = 0;
    float fps = 0.0f;
    float speed = 0.0f;
    std::array<u64, MAX_THREADS> thread_ticks{};
};

struct Capture {
    std::vector<Region> regions;

    std::uintptr_t module_start = 0;
    std::uintptr_t module_end = 0;

    std::array<ThreadRecord, MAX_THREADS> threads{};
    std::size_t thread_count = 0;
    u32 sampler_handle = 0;

    std::unique_ptr<Sample[]> samples;
    std::size_t sample_capacity = 0;
    std::size_t sample_count = 0;
    u64 dropped_samples = 0;
    u64 rounds = 0;

    std::vector<Bucket> buckets;

    u64 sampler_ticks = NO_TICKS;
    Result first_error = 0;
    std::string first_error_thread;
    double seconds = 0.0;
    double elapsed = 0.0;
    std::string started_at;
    std::string description;
    std::string report_path;

    std::array<const Common::HorizonProfiling::Counter*, Common::HorizonProfiling::kMaxCounters>
        counters{};
    std::size_t counter_count = 0;
    std::array<u64, Common::HorizonProfiling::kMaxCounters> counter_start{};
    std::array<u64, Common::HorizonProfiling::kMaxCounters> counter_end{};
};

std::atomic<bool> s_running{false};
std::mutex s_lifecycle_mutex;
std::thread s_sampler_thread;
Capture s_capture;

u64 ReadThreadTicks(Handle handle) {
    const u32 info =
        hosversionAtLeast(13, 0, 0) ? InfoType_ThreadTickCount : InfoType_ThreadTickCountDeprecated;
    u64 ticks = 0;
    if (R_FAILED(svcGetInfo(&ticks, info, handle, TickCountInfo_Total))) {
        return NO_TICKS;
    }
    return ticks;
}

double TicksToSeconds(u64 ticks) {
    return static_cast<double>(armTicksToNs(ticks)) / 1e9;
}

bool InModule(u64 address) {
    return address >= s_capture.module_start && address < s_capture.module_end;
}

const Region* FindRegion(u64 address) {
    for (const Region& region : s_capture.regions) {
        if (address >= region.start && address < region.end) {
            return &region;
        }
    }
    return nullptr;
}

bool InJit(u64 address) {
    return FindRegion(address) != nullptr;
}

bool IsInSyscall(u64 pc, u16* svc) {
    if (pc % 4 != 0 || !InModule(pc)) {
        return false;
    }
    u32 instruction;
    std::memcpy(&instruction, reinterpret_cast<const void*>(pc), sizeof(instruction));
    if ((instruction & 0xffe0001f) != 0xd4000001) {
        return false;
    }
    *svc = static_cast<u16>((instruction >> 5) & 0xffff);
    return true;
}

u8 WalkFrames(const ThreadRecord& thread, const ThreadContext& ctx,
              std::array<u64, MAX_FRAMES>& frames) {
    if constexpr (!FRAME_POINTERS) {
        return 0;
    }

    const std::uintptr_t stack_start = thread.info.stack_start;
    const std::uintptr_t stack_end = thread.info.stack_end;
    if (stack_end <= stack_start || stack_end - stack_start < 16) {
        return 0;
    }

    std::uintptr_t fp = ctx.fp;
    std::uintptr_t previous_fp = 0;
    u8 depth = 0;
    while (depth < MAX_FRAMES) {
        if (fp % 16 != 0 || fp < stack_start || fp > stack_end - 16 || fp <= previous_fp) {
            break;
        }

        u64 record[2];
        std::memcpy(record, reinterpret_cast<const void*>(fp), sizeof(record));
        const u64 return_address = record[1];
        if (!InModule(return_address) && !InJit(return_address)) {
            break;
        }

        frames[depth++] = return_address;
        if (!InModule(return_address)) {
            break;
        }

        previous_fp = fp;
        fp = record[0];
    }
    return depth;
}

void NoteFailure(const ThreadRecord& thread, Result result) {
    if (s_capture.first_error != 0) {
        return;
    }
    s_capture.first_error = result;
    s_capture.first_error_thread = thread.info.name;
}

void TakeSample(std::size_t index) {
    ThreadRecord& thread = s_capture.threads[index];
    const Handle handle = thread.info.handle;

    const Result pause_result = svcSetThreadActivity(handle, ThreadActivity_Paused);
    if (R_FAILED(pause_result)) {
        ++thread.failures;
        if (R_VALUE(pause_result) == KERNELRESULT(InvalidHandle) ||
            ++thread.consecutive_failures >= MAX_CONSECUTIVE_FAILURES) {
            thread.gone = true;
        } else {
            NoteFailure(thread, pause_result);
        }
        return;
    }

    ThreadContext ctx{};
    Result result = 0;
    for (int attempt = 0; attempt < PAUSE_RETRIES; ++attempt) {
        result = svcGetThreadContext3(&ctx, handle);
        if (R_SUCCEEDED(result)) {
            break;
        }
        svcSleepThread(PAUSE_RETRY_NS);
    }

    Sample* const sample = s_capture.sample_count < s_capture.sample_capacity
                               ? &s_capture.samples[s_capture.sample_count]
                               : nullptr;
    if (R_SUCCEEDED(result) && sample) {
        sample->pc = ctx.pc.x;
        sample->lr = ctx.lr;
        sample->thread = static_cast<u8>(index);
        sample->blocked = IsInSyscall(ctx.pc.x, &sample->svc);
        sample->depth = WalkFrames(thread, ctx, sample->frames);
    }

    svcSetThreadActivity(handle, ThreadActivity_Runnable);

    if (R_FAILED(result)) {
        ++thread.failures;
        ++thread.consecutive_failures;
        NoteFailure(thread, result);
        return;
    }

    thread.consecutive_failures = 0;
    if (sample) {
        ++s_capture.sample_count;
    } else {
        ++s_capture.dropped_samples;
    }
}

void RefreshThreads() {
    std::array<ThreadInfo, MAX_THREADS> snapshot;
    const std::size_t count =
        Common::HorizonProfiling::SnapshotThreads(snapshot.data(), snapshot.size());

    for (std::size_t i = 0; i < count; ++i) {
        const ThreadInfo& info = snapshot[i];
        if (info.handle == s_capture.sampler_handle || info.handle == CUR_THREAD_HANDLE) {
            continue;
        }
        u64 thread_id;
        if (R_FAILED(svcGetThreadId(&thread_id, info.handle)) || thread_id != info.thread_id) {
            continue;
        }

        auto* const end = s_capture.threads.begin() + s_capture.thread_count;
        auto* record = std::find_if(s_capture.threads.begin(), end, [&](const ThreadRecord& r) {
            return r.info.handle == info.handle;
        });
        if (record != end && record->gone) {
            continue;
        }
        if (record == end) {
            if (s_capture.thread_count == s_capture.threads.size()) {
                continue;
            }
            record = &s_capture.threads[s_capture.thread_count++];
            svcGetThreadPriority(&record->priority, info.handle);
            s32 preferred_core;
            svcGetThreadCoreMask(&preferred_core, &record->affinity, info.handle);
        }

        record->info = info;
    }
}

void RecordBucket() {
    if (s_capture.buckets.size() == s_capture.buckets.capacity()) {
        return;
    }

    Bucket& bucket = s_capture.buckets.emplace_back();
    bucket.wall_ticks = armGetSystemTick();
    bucket.fps = std::bit_cast<float>(
        Common::HorizonProfiling::PerfFpsBits()->load(std::memory_order_relaxed));
    bucket.speed = std::bit_cast<float>(
        Common::HorizonProfiling::PerfSpeedBits()->load(std::memory_order_relaxed));

    for (std::size_t i = 0; i < MAX_THREADS; ++i) {
        bucket.thread_ticks[i] = NO_TICKS;
        if (i >= s_capture.thread_count || s_capture.threads[i].gone) {
            continue;
        }

        ThreadRecord& thread = s_capture.threads[i];
        const u64 ticks = ReadThreadTicks(thread.info.handle);
        bucket.thread_ticks[i] = ticks;
        if (ticks == NO_TICKS) {
            continue;
        }

        if (thread.first_ticks == NO_TICKS) {
            thread.first_ticks = ticks;
            thread.first_wall = bucket.wall_ticks;
        }
        thread.last_ticks = ticks;
        thread.last_wall = bucket.wall_ticks;
    }
}

std::span<const Sample> Samples() {
    return {s_capture.samples.get(), s_capture.sample_count};
}

bool KeepLinkRegister(const Sample& sample) {
    return !InJit(sample.pc) && (InModule(sample.lr) || InJit(sample.lr));
}

std::string_view SvcName(u16 svc) {
    switch (svc) {
    case 0x0b:
        return "SleepThread";
    case 0x18:
        return "WaitSynchronization";
    case 0x1a:
        return "ArbitrateLock";
    case 0x1c:
        return "WaitProcessWideKeyAtomic";
    case 0x21:
        return "SendSyncRequest";
    case 0x22:
        return "SendSyncRequestWithUserBuffer";
    case 0x34:
        return "WaitForAddress";
    case 0x43:
        return "ReplyAndReceive";
    default:
        return "";
    }
}

std::string Label(u64 address) {
    char buffer[48];
    if (InModule(address)) {
        std::snprintf(buffer, sizeof(buffer), "m:%" PRIx64, address - s_capture.module_start);
        return buffer;
    }
    if (const Region* region = FindRegion(address)) {
        std::snprintf(buffer, sizeof(buffer), "c:%s+%" PRIx64, region->name,
                      address - region->start);
        return buffer;
    }
    std::snprintf(buffer, sizeof(buffer), "?:%" PRIx64, address);
    return buffer;
}

std::string_view Where(const Sample& sample) {
    if (sample.blocked) {
        return "blocked in the kernel";
    }
    if (const Region* region = FindRegion(sample.pc)) {
        return region->name;
    }
    if (InModule(sample.pc)) {
        return "C++ (module)";
    }
    return "unattributed";
}

double CpuShare(const ThreadRecord& thread) {
    if (thread.first_ticks == NO_TICKS || thread.last_wall <= thread.first_wall) {
        return -1.0;
    }
    return static_cast<double>(thread.last_ticks - thread.first_ticks) /
           static_cast<double>(thread.last_wall - thread.first_wall);
}

template <typename Key>
std::vector<std::pair<Key, u64>> RankByCount(const std::map<Key, u64>& counts) {
    std::vector<std::pair<Key, u64>> ranked(counts.begin(), counts.end());
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& a, const auto& b) { return a.second > b.second; });
    return ranked;
}

std::string Percent(double value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%.1f%%", value);
    return buffer;
}

void AppendSummary(std::string& out, const std::vector<std::size_t>& order,
                   const std::vector<u64>& sample_counts, const std::vector<u64>& blocked_counts) {
    char line[512];

    out += "Dekopon " DEKOPON_VERSION " profile started " + s_capture.started_at + "\n";
    std::snprintf(line, sizeof(line),
                  "%.2f s elapsed, %" PRIu64 " sampling rounds, %" PRIu64
                  " samples, %" PRIu64 " dropped (buffer holds %zu)\n",
                  s_capture.elapsed, s_capture.rounds, s_capture.sample_count,
                  s_capture.dropped_samples, s_capture.sample_capacity);
    out += line;
    out += s_capture.description;
    std::snprintf(line, sizeof(line),
                  "module base %#" PRIx64 " size %#" PRIx64 ", %zu jit regions\n",
                  s_capture.module_start, s_capture.module_end - s_capture.module_start,
                  s_capture.regions.size());
    out += line;
    out += FRAME_POINTERS ? "frame pointers: on\n"
                          : "frame pointers: off\n";
    if (s_capture.first_error != 0) {
        std::snprintf(line, sizeof(line),
                      "First sampling failure was %#x (module %d, description %d) on thread \"%s\".\n",
                      R_VALUE(s_capture.first_error), R_MODULE(s_capture.first_error),
                      R_DESCRIPTION(s_capture.first_error), s_capture.first_error_thread.c_str());
        out += line;
    }

    if (s_capture.buckets.size() >= 2) {
        const Bucket& first = s_capture.buckets.front();
        const Bucket& last = s_capture.buckets.back();
        const double wall = TicksToSeconds(last.wall_ticks - first.wall_ticks);
        if (wall > 0.0) {
            double fps_sum = 0.0;
            double speed_sum = 0.0;
            for (std::size_t i = 1; i < s_capture.buckets.size(); ++i) {
                fps_sum += s_capture.buckets[i].fps;
                speed_sum += s_capture.buckets[i].speed;
            }
            const double count = static_cast<double>(s_capture.buckets.size() - 1);
            std::snprintf(line, sizeof(line), "mean fps %.1f. mean speed %.0f%% over %.1f s\n",
                          fps_sum / count, 100.0 * speed_sum / count, wall);
            out += line;
            if (s_capture.sampler_ticks != NO_TICKS) {
                std::snprintf(line, sizeof(line), "profiler's own cost: %.1f%% of a core\n",
                              100.0 * TicksToSeconds(s_capture.sampler_ticks) / wall);
                out += line;
            }
            for (std::size_t i = 0; i < s_capture.counter_count; ++i) {
                const u64 delta = s_capture.counter_end[i] - s_capture.counter_start[i];
                std::snprintf(line, sizeof(line), "counter %-28s %12llu  %10.1f/s\n",
                              s_capture.counters[i]->name, static_cast<unsigned long long>(delta),
                              static_cast<double>(delta) / wall);
                out += line;
            }
        }
    }

    out += "\nThreads. cpu is the kernel's own accounting of time spent on a core, with 100% being one "
           "core maxed. running and blocked split the samples by whether the thread was waiting in the "
           "kernel.\n";
    out += "     cpu  samples  running  blocked  prio  mask  name\n";
    for (const std::size_t i : order) {
        const ThreadRecord& thread = s_capture.threads[i];
        const double cpu = CpuShare(thread);
        const u64 samples = sample_counts[i];
        const double blocked = samples != 0 ? 100.0 * blocked_counts[i] / samples : 0.0;
        std::snprintf(line, sizeof(line), "  %6s  %7" PRIu64 "  %6.1f%%  %6.1f%%  %#4x  %#4" PRIx64 "  %s%s\n",
                      cpu < 0.0 ? "n/a" : Percent(100.0 * cpu).c_str(), samples,
                      samples != 0 ? 100.0 - blocked : 0.0, blocked, thread.priority,
                      thread.affinity, thread.info.name, thread.gone ? " (exited)" : "");
        out += line;
    }
}

void AppendTimeline(std::string& out, const std::vector<std::size_t>& order) {
    if (s_capture.buckets.size() < 2) {
        return;
    }

    char line[512];
    std::snprintf(line, sizeof(line), "\nTimeline, %llu ms per row. fps/speed are the core's "
                                      "published per-frame values, the rest are each thread's "
                                      "share of said core:\n",
                  static_cast<unsigned long long>(BUCKET_NS / 1'000'000));
    out += line;
    for (std::size_t column = 0; column < order.size(); ++column) {
        std::snprintf(line, sizeof(line), "  T%zu = %s\n", column,
                      s_capture.threads[order[column]].info.name);
        out += line;
    }

    out += "       t    fps  speed";
    for (std::size_t column = 0; column < order.size(); ++column) {
        char column_name[16];
        std::snprintf(column_name, sizeof(column_name), "T%zu", column);
        out += "  ";
        out += column_name;
        out += " ";
    }
    out += "\n";

    const Bucket& origin = s_capture.buckets.front();
    for (std::size_t b = 1; b < s_capture.buckets.size(); ++b) {
        const Bucket& previous = s_capture.buckets[b - 1];
        const Bucket& bucket = s_capture.buckets[b];
        const u64 wall_ticks = bucket.wall_ticks - previous.wall_ticks;
        const double wall = TicksToSeconds(wall_ticks);
        if (wall <= 0.0) {
            continue;
        }

        std::snprintf(line, sizeof(line), "  %6.2f  %5.1f  %5.0f%%",
                      TicksToSeconds(bucket.wall_ticks - origin.wall_ticks), bucket.fps,
                      100.0 * bucket.speed);
        out += line;
        for (const std::size_t i : order) {
            const u64 before = previous.thread_ticks[i];
            const u64 after = bucket.thread_ticks[i];
            if (before == NO_TICKS || after == NO_TICKS || after < before) {
                out += "      -";
            } else {
                std::snprintf(line, sizeof(line), "  %5.0f%%",
                              100.0 * static_cast<double>(after - before) /
                                  static_cast<double>(wall_ticks));
                out += line;
            }
        }
        out += "\n";
    }
}

void AppendThread(std::string& out, std::size_t index, std::size_t column) {
    const ThreadRecord& thread = s_capture.threads[index];

    u64 total = 0;
    std::map<std::string_view, u64> where;
    std::map<u16, u64> blocked_in;
    std::map<std::string, u64> self_pcs;
    std::map<std::string, u64> stacks;

    for (const Sample& sample : Samples()) {
        if (sample.thread != index) {
            continue;
        }
        ++total;
        ++where[Where(sample)];
        if (sample.blocked) {
            ++blocked_in[sample.svc];
        }

        std::string label = Label(sample.pc);
        std::string key = sample.blocked ? "svc:" + std::to_string(sample.svc) : "run";
        key += ' ';
        key += label;
        if (!sample.blocked) {
            ++self_pcs[std::move(label)];
        }
        if (KeepLinkRegister(sample)) {
            key += " L";
            key += Label(sample.lr);
        }
        for (u8 i = 0; i < sample.depth; ++i) {
            key += ' ';
            key += Label(sample.frames[i]);
        }
        ++stacks[std::move(key)];
    }

    char line[512];
    std::snprintf(line, sizeof(line), "\n== Thread T%zu: %s ==\n", column, thread.info.name);
    out += line;
    if (total == 0) {
        std::snprintf(line, sizeof(line), "No samples (%" PRIu64 " failed).\n", thread.failures);
        out += line;
        return;
    }
    const double percent = 100.0 / static_cast<double>(total);

    std::snprintf(line, sizeof(line), "Where it was (%" PRIu64 " samples):\n", total);
    out += line;
    for (const auto& [name, count] : RankByCount(where)) {
        std::snprintf(line, sizeof(line), "  %5.1f%%  %7" PRIu64 "  %s\n", count * percent, count,
                      name.data());
        out += line;
    }

    if (!blocked_in.empty()) {
        out += "Blocked in:\n";
        for (const auto& [svc, count] : blocked_in) {
            std::snprintf(line, sizeof(line), "  %5.1f%%  %7" PRIu64 "  svc %#04x %s\n",
                          count * percent, count, svc, SvcName(svc).data());
            out += line;
        }
    }

    const auto ranked_self = RankByCount(self_pcs);
    std::snprintf(line, sizeof(line),
                  "Self PCs while running (%zu distinct). m: module offset, c: jit region, ?: "
                  "anything else.\n",
                  ranked_self.size());
    out += line;
    for (const auto& [label, count] : ranked_self) {
        std::snprintf(line, sizeof(line), "  %5.2f%%  %7" PRIu64 "  %s\n", count * percent, count,
                      label.c_str());
        out += line;
    }

    const auto ranked_stacks = RankByCount(stacks);
    std::snprintf(line, sizeof(line),
                  "Stacks (%zu distinct, top %zu shown).\n",
                  ranked_stacks.size(), std::min(ranked_stacks.size(), MAX_LISTED_STACKS));
    out += line;
    for (std::size_t i = 0; i < ranked_stacks.size() && i < MAX_LISTED_STACKS; ++i) {
        out += "  " + std::to_string(ranked_stacks[i].second) + " " + ranked_stacks[i].first + "\n";
    }
}

void AppendUnknownCode(std::string& out) {
    std::map<u64, u64> pages;
    for (const Sample& sample : Samples()) {
        if (!sample.blocked && !InModule(sample.pc) && !InJit(sample.pc)) {
            ++pages[sample.pc & ~u64{0xfff}];
        }
    }
    if (pages.empty()) {
        return;
    }

    const auto ranked = RankByCount(pages);
    out += "\nUnattributed code pages:\n";
    char line[512];
    for (std::size_t i = 0; i < ranked.size() && i < MAX_LISTED_UNKNOWN; ++i) {
        const auto& [page, count] = ranked[i];
        MemoryInfo info{};
        u32 page_info;
        if (R_SUCCEEDED(svcQueryMemory(&info, &page_info, page))) {
            std::snprintf(line, sizeof(line),
                          "  %7" PRIu64 "  %#" PRIx64 "  in block %#" PRIx64 "+%#" PRIx64
                          ", type %#x, perm %#x\n",
                          count, page, info.addr, info.size, info.type & MemState_Type,
                          static_cast<u32>(info.perm));
        } else {
            std::snprintf(line, sizeof(line), "  %7" PRIu64 "  %#" PRIx64 "\n", count, page);
        }
        out += line;
    }
}

std::string BuildReport() {
    std::vector<u64> sample_counts(s_capture.thread_count);
    std::vector<u64> blocked_counts(s_capture.thread_count);
    for (const Sample& sample : Samples()) {
        ++sample_counts[sample.thread];
        blocked_counts[sample.thread] += sample.blocked ? 1 : 0;
    }

    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < s_capture.thread_count; ++i) {
        if (sample_counts[i] != 0 || CpuShare(s_capture.threads[i]) > 0.0) {
            order.push_back(i);
        }
    }
    std::stable_sort(order.begin(), order.end(), [](std::size_t a, std::size_t b) {
        return CpuShare(s_capture.threads[a]) > CpuShare(s_capture.threads[b]);
    });

    std::string out;
    AppendSummary(out, order, sample_counts, blocked_counts);
    AppendTimeline(out, order);
    for (std::size_t column = 0; column < order.size(); ++column) {
        AppendThread(out, order[column], column);
    }
    AppendUnknownCode(out);
    return out;
}

void WriteReport() {
    const std::string report = BuildReport();

    FILE* file = fopen(s_capture.report_path.c_str(), "w");
    if (file) {
        fwrite(report.data(), 1, report.size(), file);
        fclose(file);
    }

    s_capture.samples.reset();
    s_capture.sample_capacity = 0;
    s_capture.buckets = {};
    s_capture.regions = {};
}

void ScanJitRegions() {
    s_capture.regions.clear();
    std::uintptr_t cursor = 0;
    u32 index = 0;
    while (s_capture.regions.size() < 64) {
        MemoryInfo info{};
        u32 page_info;
        if (R_FAILED(svcQueryMemory(&info, &page_info, cursor))) {
            break;
        }
        const std::uintptr_t region_end = info.addr + info.size;
        if (region_end <= cursor) {
            break;
        }
        cursor = region_end;

        if (info.addr >= s_capture.module_start && info.addr < s_capture.module_end) {
            continue;
        }
        const bool executable = (info.perm & Perm_X) != 0;
        const auto type = info.type & MemState_Type;
        const bool code = type == MemType_CodeStatic || type == MemType_CodeMutable ||
                          type == MemType_ProcessMem || type == MemType_CodeReadOnly ||
                          type == MemType_CodeWritable;
        if (executable && code) {
            Region region;
            std::snprintf(region.name, sizeof(region.name), "j%u", index++);
            region.start = info.addr;
            region.end = region_end;
            s_capture.regions.push_back(region);
        }
    }
}

void ReadCounters(std::array<u64, Common::HorizonProfiling::kMaxCounters>& values) {
    for (std::size_t i = 0; i < s_capture.counter_count; ++i) {
        values[i] = s_capture.counters[i]->value.load(std::memory_order_relaxed);
    }
}

void SamplerThread() {
    s_capture.sampler_handle = threadGetCurHandle();
    Common::Horizon::PinCurrentThread(Common::Horizon::CoreFrontend);
    svcSetThreadPriority(CUR_THREAD_HANDLE, SAMPLER_PRIORITY);

    const u64 own_start = ReadThreadTicks(s_capture.sampler_handle);
    const u64 start = armGetSystemTick();
    const u64 bucket_ticks = armNsToTicks(BUCKET_NS);
    u64 next_bucket = start + bucket_ticks;
    u32 rng = 0x2545f491;

    RefreshThreads();
    RecordBucket();
    s_capture.counter_count = Common::HorizonProfiling::SnapshotCounters(
        s_capture.counters.data(), s_capture.counters.size());
    ReadCounters(s_capture.counter_start);

    while (s_running.load(std::memory_order_relaxed)) {
        const u64 now = armGetSystemTick();
        s_capture.elapsed = TicksToSeconds(now - start);
        if (s_capture.elapsed >= s_capture.seconds) {
            break;
        }

        if (now >= next_bucket) {
            RefreshThreads();
            RecordBucket();
            next_bucket += bucket_ticks;
        }

        ++s_capture.rounds;
        for (std::size_t i = 0; i < s_capture.thread_count; ++i) {
            if (!s_capture.threads[i].gone) {
                TakeSample(i);
            }
        }

        if (s_capture.sample_count == 0 && s_capture.rounds >= 32) {
            break;
        }

        rng = rng * 1664525u + 1013904223u;
        svcSleepThread(SAMPLE_PERIOD_NS / 2 + rng % SAMPLE_PERIOD_NS);
    }

    RecordBucket();
    ReadCounters(s_capture.counter_end);

    const u64 own_end = ReadThreadTicks(s_capture.sampler_handle);
    if (own_start != NO_TICKS && own_end != NO_TICKS) {
        s_capture.sampler_ticks = own_end - own_start;
    }

    WriteReport();
    s_running.store(false, std::memory_order_relaxed);
}

void JoinSampler() {
    s_running.store(false, std::memory_order_relaxed);
    if (s_sampler_thread.joinable()) {
        s_sampler_thread.join();
    }
}

std::size_t FreeHeapBytes() {
#ifdef __SWITCH2__
    return 256 * 1024 * 1024;
#else
    const struct mallinfo info = mallinfo();
    const std::size_t heap = static_cast<std::size_t>(fake_heap_end - fake_heap_start);
    const std::size_t used = std::min<std::size_t>(heap, info.arena);
    return heap - used + info.fordblks;
#endif
}

bool AllocateSamples(std::size_t wanted) {
    const std::size_t budget = FreeHeapBytes() / 4 / sizeof(Sample);
    for (std::size_t count = std::min({wanted, MAX_SAMPLES, budget}); count >= MIN_SAMPLES;
         count /= 2) {
        s_capture.samples.reset(new (std::nothrow) Sample[count]);
        if (s_capture.samples) {
            s_capture.sample_capacity = count;
            return true;
        }
    }
    return false;
}

std::string DescribeClocks() {
    if (R_FAILED(clkrstInitialize())) {
        return {};
    }
    constexpr std::array<std::pair<const char*, PcvModuleId>, 3> modules{{
        {"cpu", PcvModuleId_CpuBus}, {"gpu", PcvModuleId_GPU}, {"mem", PcvModuleId_EMC}}};
    std::string out = "clocks";
    for (const auto& [name, module] : modules) {
        ClkrstSession session;
        u32 hz = 0;
        if (R_SUCCEEDED(clkrstOpenSession(&session, module, 3))) {
            clkrstGetClockRate(&session, &hz);
            clkrstCloseSession(&session);
        }
        char text[32];
        std::snprintf(text, sizeof(text), " %s %.1f", name, hz / 1e6);
        out += text;
    }
    clkrstExit();
    return out + " MHz\n";
}

} // namespace

bool IsProfileCaptureRunning() {
    return s_running.load(std::memory_order_relaxed);
}

void StartProfileCapture(float seconds, const std::string& description,
                         const std::string& report_dir) {
    std::lock_guard lock(s_lifecycle_mutex);
    if (IsProfileCaptureRunning()) {
        return;
    }
    JoinSampler();

    s_capture = Capture{};
    s_capture.seconds = seconds;
#ifdef __SWITCH2__
    s_capture.module_start = reinterpret_cast<std::uintptr_t>(__start__);
#else
    s_capture.module_start = reinterpret_cast<std::uintptr_t>(&_start);
#endif
    s_capture.module_end = reinterpret_cast<std::uintptr_t>(__end__);
    ScanJitRegions();

    std::time_t now = std::time(nullptr);
    std::tm local{};
    const bool have_time = localtime_r(&now, &local) != nullptr;
    char stamp[32] = "unknown-time";
    if (have_time) {
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
        char started[32];
        std::strftime(started, sizeof(started), "%Y-%m-%d %H:%M:%S", &local);
        s_capture.started_at = started;
    }
    s_capture.description = description + DescribeClocks();

    std::string name = "profile-" + std::string(stamp) + ".txt";
    std::string dir = report_dir.empty() ? "sdmc:/switch/dekopon/log/" : report_dir;
    if (!dir.empty() && dir.back() != '/') {
        dir += '/';
    }
    s_capture.report_path = dir + name;

    std::array<ThreadInfo, MAX_THREADS> threads;
    const std::size_t thread_count =
        Common::HorizonProfiling::SnapshotThreads(threads.data(), threads.size());
    if (thread_count == 0) {
        return;
    }

    const double rounds = seconds * 1e9 / SAMPLE_PERIOD_NS;
    if (!AllocateSamples(static_cast<std::size_t>(rounds * static_cast<double>(thread_count + 2)))) {
        s_capture = Capture{};
        return;
    }
    s_capture.buckets.reserve(static_cast<std::size_t>(seconds * 1e9 / BUCKET_NS) + 8);

    s_running.store(true, std::memory_order_relaxed);
    s_sampler_thread = std::thread(SamplerThread);
}

void StopProfileCapture() {
    s_running.store(false, std::memory_order_relaxed);
}

void ShutdownProfileCapture() {
    std::lock_guard lock(s_lifecycle_mutex);
    JoinSampler();
}

} // namespace SwitchFrontend

#endif // __SWITCH__
