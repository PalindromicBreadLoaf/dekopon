// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include "common/assert.h"
#include "common/logging/log.h"
#include "common/microprofile.h"
#include "video_core/renderer_deko3d/dk_common.h"
#include "video_core/renderer_deko3d/dk_scheduler.h"

MICROPROFILE_DEFINE(Deko3D_Flush, "Deko3D", "Flush", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_Wait, "Deko3D", "Wait", MP_RGB(100, 160, 220));

namespace Deko3D {

Scheduler::Scheduler(DkDevice device_, DkQueue queue_) : device{device_}, queue{queue_} {
    chunks.resize(NumChunks);
    for (Chunk& chunk : chunks) {
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device, ChunkSize);
        maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        chunk.memblock = dkMemBlockCreate(&maker);
    }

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
}

void Scheduler::BeginList() {
    AttachNextChunk(0);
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
        LOG_WARNING(Render, "deko3d: command memory grew to {} chunks", chunks.size());
    } else if (!IsFree(chunks[next_chunk].tick)) {
        const u64 tick = chunks[next_chunk].tick;
        KickSubmitted();
        {
            MICROPROFILE_SCOPE(Deko3D_Wait);
            dkFenceWait(&fences[tick % NumFences], -1);
        }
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
    if (tick >= current_tick) {
        Flush();
    }
    if (tick <= completed_tick) {
        return;
    }
    const u32 slot = static_cast<u32>(tick % NumFences);
    if (fence_ticks[slot] == tick) {
        KickSubmitted();
        MICROPROFILE_SCOPE(Deko3D_Wait);
        dkFenceWait(&fences[slot], -1);
    }
    completed_tick = std::max(completed_tick, tick);
}

void Scheduler::Flush(bool flush_l2) {
    MICROPROFILE_SCOPE(Deko3D_Flush);
    const u32 slot = static_cast<u32>(current_tick % NumFences);
    if (fence_ticks[slot] != 0 && fence_ticks[slot] > completed_tick) {
        KickSubmitted();
        {
            MICROPROFILE_SCOPE(Deko3D_Wait);
            dkFenceWait(&fences[slot], -1);
        }
        completed_tick = std::max(completed_tick, fence_ticks[slot]);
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
