// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>
#include "common/alignment.h"
#include "common/common_types.h"
#include "video_core/renderer_deko3d/uam_heap.h"

namespace {

constexpr std::size_t ChunkSize = 1 << 20;
constexpr std::size_t HeaderSize = 16;
constexpr std::size_t Granule = 16;
constexpr std::size_t MaxBlockSize = 4096;
constexpr std::size_t NumClasses = MaxBlockSize / Granule + 1;

constexpr u64 Tag = 0xD5A7E11Bull << 32;

struct FreeBlock {
    FreeBlock* next;
};

bool active = false;
std::vector<void*> chunks;
u8* bump = nullptr;
u8* bump_end = nullptr;
std::array<FreeBlock*, NumClasses> free_lists{};

u64& TagWord(void* ptr) {
    return *reinterpret_cast<u64*>(static_cast<u8*>(ptr) - sizeof(u64));
}

bool Owns(void* ptr) {
    return (TagWord(ptr) & ~0xFFFFFFFFull) == Tag;
}

std::size_t PayloadSize(void* ptr) {
    return static_cast<u32>(TagWord(ptr)) - HeaderSize;
}

void* Allocate(std::size_t size) {
    if (size > MaxBlockSize - HeaderSize) {
        return nullptr;
    }
    const std::size_t block = Common::AlignUp(size + HeaderSize, Granule);
    FreeBlock*& head = free_lists[block / Granule];
    u8* base;
    if (head) {
        base = reinterpret_cast<u8*>(head);
        head = head->next;
    } else {
        if (static_cast<std::size_t>(bump_end - bump) < block) {
            void* chunk = std::malloc(ChunkSize);
            if (!chunk) {
                return nullptr;
            }
            chunks.push_back(chunk);
            bump = static_cast<u8*>(chunk);
            bump_end = bump + ChunkSize;
        }
        base = bump;
        bump += block;
    }
    *reinterpret_cast<u64*>(base + HeaderSize - sizeof(u64)) = Tag | block;
    return base + HeaderSize;
}

void Release(void* ptr) {
    const std::size_t block = PayloadSize(ptr) + HeaderSize;
    auto* node = reinterpret_cast<FreeBlock*>(static_cast<u8*>(ptr) - HeaderSize);
    node->next = free_lists[block / Granule];
    free_lists[block / Granule] = node;
}

} // namespace

extern "C" {

void UamHeapBegin() {
    active = true;
}

void UamHeapEnd() {
    for (void* chunk : chunks) {
        std::free(chunk);
    }
    chunks.clear();
    free_lists.fill(nullptr);
    bump = bump_end = nullptr;
    active = false;
}

void* UamHeapExport(void* ptr) {
    if (!ptr || !active || !Owns(ptr)) {
        return ptr;
    }
    const std::size_t size = PayloadSize(ptr);
    void* copy = std::malloc(size);
    if (copy) {
        std::memcpy(copy, ptr, size);
    }
    return copy;
}

void* UamMalloc(std::size_t size) {
    if (active) {
        if (void* ptr = Allocate(size)) {
            return ptr;
        }
    }
    return std::malloc(size);
}

void* UamCalloc(std::size_t count, std::size_t size) {
    if (active && (size == 0 || count <= MaxBlockSize / size)) {
        if (void* ptr = Allocate(count * size)) {
            std::memset(ptr, 0, count * size);
            return ptr;
        }
    }
    return std::calloc(count, size);
}

void* UamAlignedAlloc(std::size_t alignment, std::size_t size) {
    if (active && alignment <= Granule) {
        if (void* ptr = Allocate(size)) {
            return ptr;
        }
    }
    return std::aligned_alloc(alignment, size);
}

void UamFree(void* ptr) {
    if (!ptr) {
        return;
    }
    if (active && Owns(ptr)) {
        Release(ptr);
        return;
    }
    std::free(ptr);
}

void* UamRealloc(void* ptr, std::size_t size) {
    if (!active || (ptr && !Owns(ptr))) {
        return std::realloc(ptr, size);
    }
    if (!ptr) {
        return UamMalloc(size);
    }
    const std::size_t old_size = PayloadSize(ptr);
    if (size <= old_size) {
        return ptr;
    }
    void* grown = UamMalloc(size);
    if (grown) {
        std::memcpy(grown, ptr, old_size);
        Release(ptr);
    }
    return grown;
}

void* UamOperatorNew(std::size_t size) {
    if (active) {
        if (void* ptr = Allocate(size)) {
            return ptr;
        }
    }
    return ::operator new(size);
}

void* UamOperatorNewArray(std::size_t size) {
    if (active) {
        if (void* ptr = Allocate(size)) {
            return ptr;
        }
    }
    return ::operator new[](size);
}

void UamOperatorDelete(void* ptr) {
    if (ptr && active && Owns(ptr)) {
        Release(ptr);
        return;
    }
    ::operator delete(ptr);
}

void UamOperatorDeleteArray(void* ptr) {
    if (ptr && active && Owns(ptr)) {
        Release(ptr);
        return;
    }
    ::operator delete[](ptr);
}

void UamOperatorDeleteSized(void* ptr, std::size_t) {
    UamOperatorDelete(ptr);
}

void UamOperatorDeleteArraySized(void* ptr, std::size_t) {
    UamOperatorDeleteArray(ptr);
}

} // extern "C"
