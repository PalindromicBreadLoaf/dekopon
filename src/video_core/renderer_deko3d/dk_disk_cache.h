// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdio>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include "common/common_types.h"

namespace Deko3D {

/// Per-title file of compiled shaders and their compiler inputs.
class ShaderDiskCache {
public:
    enum class Type : u8 {
        VertexInput = 0,
        VertexLink = 1,
        VertexShader = 2,
        FragmentInput = 3,
        FragmentShader = 4,
    };

    struct Entry {
        Type type;
        u64 hash;
        u64 source_hash;
        std::vector<u8> data;
    };

    ShaderDiskCache() = default;
    ~ShaderDiskCache();

    ShaderDiskCache(const ShaderDiskCache&) = delete;
    ShaderDiskCache& operator=(const ShaderDiskCache&) = delete;

    std::vector<Entry> Open(u64 program_id, bool prefer_spirv);

    void AppendInput(Type type, u64 hash, std::span<const u8> data);
    void AppendShader(Type type, u64 hash, u64 source_hash, std::span<const u8> dksh);
    void AppendVertexLink(u64 config_hash, u64 source_hash);

    void Close();

private:
    void Append(Type type, u64 hash, u64 source_hash, std::span<const u8> data);
    bool Rewrite(const std::string& path, std::span<const Entry> entries);

    std::FILE* file = nullptr;
    std::set<std::pair<Type, u64>> known_inputs;
};

} // namespace Deko3D
