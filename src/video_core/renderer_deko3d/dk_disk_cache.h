// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdio>
#include <span>
#include <vector>
#include "common/common_types.h"

namespace Deko3D {

/// Per-title file of compiled DKSH blobs, keyed by the same config hashes the rasterizer's
/// in-memory shader maps use, so a title's shaders only go through uam once.
class ShaderDiskCache {
public:
    enum class Stage : u8 {
        Vertex = 0,
        Fragment = 1,
    };

    struct Entry {
        Stage stage;
        u64 hash;
        std::vector<u8> dksh;
    };

    ShaderDiskCache() = default;
    ~ShaderDiskCache();

    ShaderDiskCache(const ShaderDiskCache&) = delete;
    ShaderDiskCache& operator=(const ShaderDiskCache&) = delete;

    /// Opens the cache of the program and returns what it holds. A cache written by a build with
    /// different shader generator sources is discarded.
    std::vector<Entry> Open(u64 program_id);

    void Append(Stage stage, u64 hash, std::span<const u8> dksh);

    void Close();

private:
    std::FILE* file = nullptr;
};

} // namespace Deko3D
