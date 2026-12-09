// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <switch.h>

#include "citra_switch/horizon_heap.h"

extern "C" {
extern char* fake_heap_start;
extern char* fake_heap_end;
}

namespace {
std::size_t s_unusable_bytes;
}

// Let's try not to immediately die if there was memory leaked prior
// (Or let's not leak memory but we can't guarantee that for some reason)
extern "C" void __libnx_initheap() {
    u64 base = 0;
    u64 size = 0;
    if (envHasHeapOverride()) {
        base = reinterpret_cast<u64>(envGetHeapOverrideAddr());
        size = envGetHeapOverrideSize();
    } else {
        u64 total = 0;
        u64 used = 0;
        svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
        svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
        size = (total - used - 0x200000) & ~u64{0x1FFFFF};
        void* heap = nullptr;
        if (R_FAILED(svcSetHeapSize(&heap, size))) {
            diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
        }
        base = reinterpret_cast<u64>(heap);
    }

    const u64 end = base + size;
    u64 best_start = base;
    u64 best_size = 0;
    u64 span_start = base;
    for (u64 addr = base; addr < end;) {
        MemoryInfo info{};
        u32 page_info = 0;
        if (R_FAILED(svcQueryMemory(&info, &page_info, addr))) {
            best_start = base;
            best_size = size;
            break;
        }
        const u64 next = info.addr + info.size < end ? info.addr + info.size : end;
        if (info.perm != Perm_Rw || info.attr != 0) {
            span_start = next;
        } else if (next - span_start > best_size) {
            best_start = span_start;
            best_size = next - span_start;
        }
        addr = next;
    }

    s_unusable_bytes = size - best_size;
    fake_heap_start = reinterpret_cast<char*>(best_start);
    fake_heap_end = reinterpret_cast<char*>(best_start + best_size);
}

namespace SwitchFrontend {
std::size_t GetUnusableHeapBytes() {
    return s_unusable_bytes;
}
} // namespace SwitchFrontend

extern "C" [[noreturn]] void __wrap_abort() {
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
}
