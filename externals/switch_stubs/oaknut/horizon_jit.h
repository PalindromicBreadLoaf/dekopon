// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

// libnx JIT wrapper for oaknut
#pragma once

#include <cstddef>

namespace oaknut::horizon {

// `handle` owns the underlying libnx Jit
struct JitAllocation {
    void* handle;
    void* rw;
    void* rx;
};

// Allocates `size` bytes of dual-mapped RW/RX memory via libnx jitCreate.
JitAllocation JitAllocate(std::size_t size);

// Releases an allocation previously returned by JitAllocate.
void JitFree(void* handle);

// Makes `size` bytes written through rw at `offset` into the allocation visible at rx.
void JitPublish(void* handle, std::size_t offset, std::size_t size);

} // namespace oaknut::horizon
