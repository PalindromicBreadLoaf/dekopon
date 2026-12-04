// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <vector>
#include <deko3d.h>
#include "common/common_types.h"

namespace Deko3D {

// Owns the one command buffer every rasterizer draw and texture transfer records into.

enum class GpuWork : u8 {
    Other,
    Draw,
    UberDraw,
    ShadowDraw,
    Clear,
    Blit,
    Copy,
    Upload,
    Download,
    Reinterpret,
    Count
};

class Scheduler {
public:
    explicit Scheduler(DkDevice device, DkQueue queue);
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    [[nodiscard]] DkCmdBuf CmdBuf() const noexcept {
        return cmdbuf;
    }

    [[nodiscard]] u64 CurrentTick() const noexcept {
        return current_tick;
    }

    u64 CompletedTick();

    bool IsFree(u64 tick) {
        return tick <= completed_tick || tick <= CompletedTick();
    }

    /// Blocks until `tick` has executed.
    void Wait(u64 tick);

    void Flush(bool flush_l2 = false);

    void Finish();

    /// Attributes GPU time from here on to `work`.
    void MarkWork(GpuWork work);

    /// Bump on every flush.
    [[nodiscard]] u64 StateGeneration() const noexcept {
        return current_tick;
    }

    [[nodiscard]] bool ShouldFlush() const noexcept {
        return chunks_this_tick >= FlushChunkThreshold;
    }

private:
    static constexpr u32 ChunkSize = 128 * 1024;
    static constexpr u32 NumChunks = 48;
    static constexpr u32 FlushChunkThreshold = NumChunks / 3;
    static constexpr u32 NumFences = 64;
    static constexpr u32 ListsPerKick = 4;

    struct Chunk {
        DkMemBlock memblock = nullptr;
        u64 tick = 0;
    };

    void BeginList();
    void KickSubmitted();
    void ReportTimestamp(u32 index);
    void CollectTimestamps(u64 tick);
    static void AddMemoryCallback(void* user, DkCmdBuf cmdbuf, size_t min_size);
    void AttachNextChunk(size_t min_size);

    DkDevice device;
    DkQueue queue;
    DkCmdBuf cmdbuf = nullptr;

    std::vector<Chunk> chunks;
    u32 next_chunk = 0;
    u32 active_chunk = 0;
    u32 chunks_this_tick = 0;

    std::array<DkFence, NumFences> fences{};
    std::array<u64, NumFences> fence_ticks{};
    u64 current_tick = 1;
    u64 completed_tick = 0;
    u64 kicked_tick = 0;

    static constexpr u32 MaxMarksPerList = 64;
    static constexpr u32 ReportsPerList = MaxMarksPerList + 3;
    struct ListMarks {
        std::array<GpuWork, MaxMarksPerList> work{};
        u32 count = 0;
    };
    DkMemBlock timestamp_memblock = nullptr;
    std::array<ListMarks, NumFences> list_marks{};
    ListMarks open_marks{};
    GpuWork current_work = GpuWork::Other;
    u64 last_list_end = 0;
    u64 last_fragments = 0;
    u64 last_samples = 0;
};

// Sub-allocates a GPU-visible region linearly.

class FencedRing {
public:
    void Init(Scheduler& scheduler, u32 capacity, u32 num_segments = 16);

    u32 Allocate(u32 count, u32 alignment, bool* wrapped = nullptr);

    void Retire();

    void Trim(u32 offset, u32 used) {
        head = offset + used;
    }

    void Touch(u32 offset, u32 count) {
        Tag(offset, offset + count, scheduler->CurrentTick());
    }

    /// Long-lived data this far behind the head should be re-uploaded to prevent
    /// a drain of the GPU
    [[nodiscard]] bool IsDueForRelocation(u32 offset) const noexcept {
        return (head + capacity - offset) % capacity >= capacity / 2;
    }

    [[nodiscard]] u32 Capacity() const noexcept {
        return capacity;
    }

private:
    void Claim(u32 begin, u32 end);
    void Tag(u32 begin, u32 end, u64 tick);

    Scheduler* scheduler = nullptr;
    u32 capacity = 0;
    u32 segment_size = 0;
    u32 head = 0;
    u32 retired = 0;
    std::vector<u64> segment_ticks;
};

} // namespace Deko3D
