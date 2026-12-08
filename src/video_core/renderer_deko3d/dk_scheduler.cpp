// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <chrono>
#include "common/deko3d_name.h"
#include "common/assert.h"
#include "common/horizon_profiling.h"
#include "common/logging/log.h"
#include "common/microprofile.h"
#include "video_core/renderer_deko3d/dk_common.h"
#include "video_core/renderer_deko3d/dk_scheduler.h"

MICROPROFILE_DEFINE(Deko3D_Flush, DEKO3D_NAME, "Flush", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_Wait, DEKO3D_NAME, "Wait", MP_RGB(100, 160, 220));

namespace Deko3D {

namespace {

Common::HorizonProfiling::Counter g_flushes{"dk.flushes"};
Common::HorizonProfiling::Counter g_waits{"dk.fence_waits"};
Common::HorizonProfiling::Counter g_wait_us{"dk.fence_wait_us"};
Common::HorizonProfiling::Counter g_current_waits{"dk.waits_on_current_list"};
Common::HorizonProfiling::Counter g_current_wait_us{"dk.waits_on_current_list_us"};
Common::HorizonProfiling::Counter g_gpu_span_ticks{"dk.gpu_span_ticks"};
Common::HorizonProfiling::Counter g_gpu_fragments{"dk.gpu_fragment_invocations"};
Common::HorizonProfiling::Counter g_gpu_samples{"dk.gpu_samples_passed"};
std::array<Common::HorizonProfiling::Counter, static_cast<std::size_t>(GpuWork::Count)> g_gpu_work{
    Common::HorizonProfiling::Counter{"dk.gpu.other"},
    Common::HorizonProfiling::Counter{"dk.gpu.draw"},
    Common::HorizonProfiling::Counter{"dk.gpu.uber_draw"},
    Common::HorizonProfiling::Counter{"dk.gpu.shadow_draw"},
    Common::HorizonProfiling::Counter{"dk.gpu.clear"},
    Common::HorizonProfiling::Counter{"dk.gpu.blit"},
    Common::HorizonProfiling::Counter{"dk.gpu.copy"},
    Common::HorizonProfiling::Counter{"dk.gpu.upload"},
    Common::HorizonProfiling::Counter{"dk.gpu.download"},
    Common::HorizonProfiling::Counter{"dk.gpu.reinterpret"},
};

struct TimestampReport {
    u64 payload;
    u64 timestamp;
};


u64 TimedFenceWait(DkFence* fence) {
    MICROPROFILE_SCOPE(Deko3D_Wait);
    const auto start = std::chrono::steady_clock::now();
    dkFenceWait(fence, -1);
    const auto us = static_cast<u64>(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count());
    g_waits.Add();
    g_wait_us.Add(us);
    return us;
}

} // Anonymous namespace

Scheduler::Scheduler(DkDevice device_, DkQueue queue_) : device{device_}, queue{queue_} {
    chunks.resize(NumChunks);
    for (Chunk& chunk : chunks) {
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device, ChunkSize);
        maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        chunk.memblock = dkMemBlockCreate(&maker);
    }

    DkMemBlockMaker timestamp_maker;
    dkMemBlockMakerDefaults(&timestamp_maker, device,
                            AlignUp(static_cast<u32>(NumFences * ReportsPerList * sizeof(TimestampReport)),
                                         DK_MEMBLOCK_ALIGNMENT));
    timestamp_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
    timestamp_memblock = dkMemBlockCreate(&timestamp_maker);

    DkCmdBufMaker maker;
    dkCmdBufMakerDefaults(&maker, device);
    maker.userData = this;
    maker.cbAddMem = &Scheduler::AddMemoryCallback;
    cmdbuf = dkCmdBufCreate(&maker);
    BeginList();
}

Scheduler::~Scheduler() {
    dkQueueWaitIdle(queue);
    dkCmdBufDestroy(cmdbuf);
    for (Chunk& chunk : chunks) {
        dkMemBlockDestroy(chunk.memblock);
    }
    dkMemBlockDestroy(timestamp_memblock);
}

void Scheduler::ReportTimestamp(u32 index) {
    const u32 base = static_cast<u32>(current_tick % NumFences) * ReportsPerList;
    dkCmdBufReportCounter(cmdbuf, DkCounter_Timestamp,
                          dkMemBlockGetGpuAddr(timestamp_memblock) +
                              (base + index) * sizeof(TimestampReport));
}

void Scheduler::MarkWork(GpuWork work) {
    ListMarks& marks = open_marks;
    if (work == current_work || marks.count + 1 >= MaxMarksPerList) {
        return;
    }
    marks.work[marks.count++] = current_work;
    ReportTimestamp(marks.count);
    current_work = work;
}

void Scheduler::CollectTimestamps(u64 tick) {
    const auto* const reports =
        static_cast<const TimestampReport*>(dkMemBlockGetCpuAddr(timestamp_memblock)) +
        (tick % NumFences) * ReportsPerList;
    const ListMarks& marks = list_marks[tick % NumFences];
    for (u32 i = 0; i < marks.count; ++i) {
        if (reports[i + 1].timestamp > reports[i].timestamp) {
            g_gpu_work[static_cast<std::size_t>(marks.work[i])].Add(reports[i + 1].timestamp -
                                                                    reports[i].timestamp);
        }
    }
    const u64 end = reports[marks.count].timestamp;
    if (last_list_end != 0 && end > last_list_end) {
        g_gpu_span_ticks.Add(end - last_list_end);
    }
    last_list_end = end;

    const u64 fragments = reports[MaxMarksPerList + 1].payload;
    const u64 samples = reports[MaxMarksPerList + 2].payload;
    if (last_fragments != 0 && fragments > last_fragments) {
        g_gpu_fragments.Add(fragments - last_fragments);
    }
    if (last_samples != 0 && samples > last_samples) {
        g_gpu_samples.Add(samples - last_samples);
    }
    last_fragments = fragments;
    last_samples = samples;
}

void Scheduler::BeginList() {
    AttachNextChunk(0);
    open_marks.count = 0;
    ReportTimestamp(0);
    dkCmdBufBarrier(cmdbuf, DkBarrier_Fragments, DkInvalidateFlags_L2Cache);
}

void Scheduler::AddMemoryCallback(void* user, DkCmdBuf, size_t min_size) {
    static_cast<Scheduler*>(user)->AttachNextChunk(min_size);
}

void Scheduler::AttachNextChunk(size_t min_size) {
    ASSERT(min_size <= ChunkSize);
    chunks[active_chunk].tick = current_tick;

    if (chunks[next_chunk].tick >= current_tick) {
        Chunk chunk;
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device, ChunkSize);
        maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        chunk.memblock = dkMemBlockCreate(&maker);
        chunks.insert(chunks.begin() + next_chunk, chunk);
        if (active_chunk >= next_chunk) {
            ++active_chunk;
        }
        LOG_WARNING(Render, DEKO3D_NAME ": command memory grew to {} chunks", chunks.size());
    } else if (!IsFree(chunks[next_chunk].tick)) {
        const u64 tick = chunks[next_chunk].tick;
        KickSubmitted();
        TimedFenceWait(&fences[tick % NumFences]);
        completed_tick = std::max(completed_tick, tick);
    }

    active_chunk = next_chunk;
    next_chunk = (next_chunk + 1) % static_cast<u32>(chunks.size());
    chunks[active_chunk].tick = current_tick;
    ++chunks_this_tick;
    dkCmdBufAddMemory(cmdbuf, chunks[active_chunk].memblock, 0, ChunkSize);
}

u64 Scheduler::CompletedTick() {
    while (completed_tick + 1 < current_tick) {
        const u64 tick = completed_tick + 1;
        if (dkFenceWait(&fences[tick % NumFences], 0) != DkResult_Success) {
            break;
        }
        completed_tick = tick;
    }
    return completed_tick;
}

void Scheduler::Wait(u64 tick) {
    const bool current = tick >= current_tick;
    if (current) {
        Flush();
    }
    if (tick <= completed_tick) {
        return;
    }
    const u32 slot = static_cast<u32>(tick % NumFences);
    if (fence_ticks[slot] == tick) {
        KickSubmitted();
        const u64 us = TimedFenceWait(&fences[slot]);
        if (current) {
            g_current_waits.Add();
            g_current_wait_us.Add(us);
        }
    }
    completed_tick = std::max(completed_tick, tick);
}

void Scheduler::Flush(bool flush_l2) {
    MICROPROFILE_SCOPE(Deko3D_Flush);
    const u32 slot = static_cast<u32>(current_tick % NumFences);
    g_flushes.Add();
    if (fence_ticks[slot] != 0 && fence_ticks[slot] > completed_tick) {
        KickSubmitted();
        TimedFenceWait(&fences[slot]);
        completed_tick = std::max(completed_tick, fence_ticks[slot]);
    }
    if (fence_ticks[slot] != 0) {
        CollectTimestamps(fence_ticks[slot]);
    }

    open_marks.work[open_marks.count++] = current_work;
    ReportTimestamp(open_marks.count);
    list_marks[slot] = open_marks;
    {
        const DkGpuAddr base = dkMemBlockGetGpuAddr(timestamp_memblock) +
                               (current_tick % NumFences) * ReportsPerList * sizeof(TimestampReport);
        dkCmdBufReportCounter(cmdbuf, DkCounter_FragmentShaderInvocations,
                              base + (MaxMarksPerList + 1) * sizeof(TimestampReport));
        dkCmdBufReportCounter(cmdbuf, DkCounter_SamplesPassed,
                              base + (MaxMarksPerList + 2) * sizeof(TimestampReport));
    }
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmdbuf));
    dkQueueSignalFence(queue, &fences[slot], flush_l2);
    if (flush_l2 || current_tick - kicked_tick >= ListsPerKick) {
        dkQueueFlush(queue);
        kicked_tick = current_tick;
    }
    fence_ticks[slot] = current_tick;
    chunks[active_chunk].tick = current_tick;

    ++current_tick;
    chunks_this_tick = 0;

    dkCmdBufClear(cmdbuf);
    BeginList();
}

void Scheduler::KickSubmitted() {
    if (kicked_tick + 1 < current_tick) {
        dkQueueFlush(queue);
        kicked_tick = current_tick - 1;
    }
}

void Scheduler::Finish() {
    Wait(current_tick);
}

void FencedRing::Init(Scheduler& scheduler_, u32 capacity_, u32 num_segments) {
    scheduler = &scheduler_;
    capacity = capacity_;
    segment_size = capacity / num_segments;
    segment_ticks.assign(num_segments, 0);
    head = 0;
    retired = 0;
}

void FencedRing::Claim(u32 begin, u32 end) {
    const u32 first = begin / segment_size;
    const u32 last = std::min((end - 1) / segment_size, static_cast<u32>(segment_ticks.size() - 1));
    for (u32 segment = first; segment <= last; ++segment) {
        const bool continuing = begin != 0 && segment == (begin - 1) / segment_size;
        if (!continuing) {
            scheduler->Wait(segment_ticks[segment]);
        }
    }
}

void FencedRing::Tag(u32 begin, u32 end, u64 tick) {
    if (end <= begin) {
        return;
    }
    const u32 first = begin / segment_size;
    const u32 last = std::min((end - 1) / segment_size, static_cast<u32>(segment_ticks.size() - 1));
    for (u32 segment = first; segment <= last; ++segment) {
        segment_ticks[segment] = std::max(segment_ticks[segment], tick);
    }
}

void FencedRing::Retire() {
    const u64 tick = scheduler->CurrentTick();
    if (head < retired) {
        Tag(retired, capacity, tick);
        Tag(0, head, tick);
    } else {
        Tag(retired, head, tick);
    }
    retired = head;
}

u32 FencedRing::Allocate(u32 count, u32 alignment, bool* wrapped) {
    ASSERT(count <= capacity);
    u32 offset = AlignUp(head, alignment);
    bool did_wrap = false;
    if (offset + count > capacity) {
        offset = 0;
        did_wrap = true;
    }
    if (count != 0) {
        Claim(offset, offset + count);
    }
    head = offset + count;
    if (wrapped != nullptr) {
        *wrapped = did_wrap;
    }
    return offset;
}

} // namespace Deko3D
