// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include "common/common_types.h"
#include "core/memory.h"

namespace VideoCore {

/// Conservative per-page record of where the cache may hold GPU-written data
/// the guest has not seen yet to ideally skip cache flushes.
class DirtyPageMap {
public:
    void Mark(PAddr start, PAddr end) {
        ForEachPage(
            start, end,
            [start, end](std::atomic<u64>& word, u64 bit, std::atomic<u32>& extent, PAddr page) {
                const u32 lo = start > page ? start - page : 0;
                const u32 hi = std::min<PAddr>(end - page, Memory::CITRA_PAGE_SIZE);
                u32 current = extent.load(std::memory_order_relaxed);
                for (;;) {
                    const u32 merged = (word.load(std::memory_order_relaxed) & bit)
                                           ? Union(current, Pack(lo, hi))
                                           : Pack(lo, hi);
                    if (merged == current ||
                        extent.compare_exchange_weak(current, merged, std::memory_order_release,
                                                     std::memory_order_relaxed)) {
                        break;
                    }
                }
                if (!(word.load(std::memory_order_relaxed) & bit)) {
                    word.fetch_or(bit, std::memory_order_release);
                }
            });
    }

    void Clear(PAddr page_addr) {
        ForEachPage(page_addr, page_addr + 1,
                    [](std::atomic<u64>& word, u64 bit, std::atomic<u32>&, PAddr) {
                        word.fetch_and(~bit, std::memory_order_release);
                    });
    }

    void ClearAll() {
        for (auto& word : fcram) {
            word.store(0, std::memory_order_release);
        }
        for (auto& word : vram) {
            word.store(0, std::memory_order_release);
        }
    }

    [[nodiscard]] bool MayBeDirty(PAddr start, u32 size) const {
        const PAddr end = start + size;
        const bool in_fcram = start >= Memory::FCRAM_PADDR && end <= Memory::FCRAM_N3DS_PADDR_END;
        const bool in_vram = start >= Memory::VRAM_PADDR && end <= Memory::VRAM_PADDR_END;
        if (end <= start || (!in_fcram && !in_vram)) {
            return true;
        }
        const PAddr base = in_fcram ? Memory::FCRAM_PADDR : Memory::VRAM_PADDR;
        const auto* words = in_fcram ? fcram.data() : vram.data();
        const auto* extents = in_fcram ? fcram_extents.data() : vram_extents.data();
        for (u32 page = (start - base) >> Memory::CITRA_PAGE_BITS;
             page <= (end - 1 - base) >> Memory::CITRA_PAGE_BITS; ++page) {
            if (!(words[page / 64].load(std::memory_order_acquire) & (u64{1} << (page % 64)))) {
                continue;
            }
            const PAddr page_addr = base + (page << Memory::CITRA_PAGE_BITS);
            const u32 lo = start > page_addr ? start - page_addr : 0;
            const u32 hi = std::min<PAddr>(end - page_addr, Memory::CITRA_PAGE_SIZE);
            const u32 extent = extents[page].load(std::memory_order_acquire);
            if (lo < (extent >> 16) && (extent & 0xFFFF) < hi) {
                return true;
            }
        }
        return false;
    }

private:
    static constexpr u32 FcramPages = Memory::FCRAM_N3DS_SIZE >> Memory::CITRA_PAGE_BITS;
    static constexpr u32 VramPages = Memory::VRAM_SIZE >> Memory::CITRA_PAGE_BITS;

    // Byte range [lo, hi) within a page that may be dirty (packed as lo | hi << 16). Reads of a
    // dirty page that miss it skip the flush.
    static constexpr u32 Pack(u32 lo, u32 hi) {
        return lo | (hi << 16);
    }
    static constexpr u32 Union(u32 a, u32 b) {
        return Pack(std::min(a & 0xFFFF, b & 0xFFFF), std::max(a >> 16, b >> 16));
    }

    template <typename Func>
    void ForEachPage(PAddr start, PAddr end, Func&& func) {
        const auto visit = [&](std::atomic<u64>* words, std::atomic<u32>* extents, PAddr base,
                               PAddr base_end) {
            const PAddr lo = std::max(start, base);
            const PAddr hi = std::min(end, base_end);
            if (lo >= hi) {
                return;
            }
            for (u32 page = (lo - base) >> Memory::CITRA_PAGE_BITS;
                 page <= (hi - 1 - base) >> Memory::CITRA_PAGE_BITS; ++page) {
                func(words[page / 64], u64{1} << (page % 64), extents[page],
                     base + (page << Memory::CITRA_PAGE_BITS));
            }
        };
        visit(fcram.data(), fcram_extents.data(), Memory::FCRAM_PADDR,
              Memory::FCRAM_N3DS_PADDR_END);
        visit(vram.data(), vram_extents.data(), Memory::VRAM_PADDR, Memory::VRAM_PADDR_END);
    }

    std::array<std::atomic<u64>, FcramPages / 64> fcram{};
    std::array<std::atomic<u64>, VramPages / 64> vram{};
    std::array<std::atomic<u32>, FcramPages> fcram_extents{};
    std::array<std::atomic<u32>, VramPages> vram_extents{};
};

} // namespace VideoCore
