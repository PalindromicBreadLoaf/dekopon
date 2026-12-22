// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <fmt/format.h>
#include "common/deko3d_name.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/scm_rev.h"
#include "video_core/renderer_deko3d/dk_disk_cache.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"
#include "video_core/renderer_deko3d/dk_shader_source.h"

namespace Deko3D {
namespace {

using Type = ShaderDiskCache::Type;
using Entry = ShaderDiskCache::Entry;

constexpr u32 Magic = 0x3143'4B44; // "DKC1"
constexpr u32 FormatVersion = 7;
constexpr u32 MaxBlobSize = 1u << 20;

struct Header {
    u32 magic;
    u32 version;
    u64 input_layout;
    u32 compiler_revision;
    u32 padding;
    char generator[64];
};
static_assert(sizeof(Header) == 88);

struct RecordHeader {
    Type type;
    u8 padding[3];
    u32 size;
    u64 hash;
    u64 source_hash;
};
static_assert(sizeof(RecordHeader) == 24);

Header MakeHeader() {
    Header header{};
    header.magic = Magic;
    header.version = FormatVersion;
    header.input_layout = ShaderInputLayout;
    header.compiler_revision = ShaderCompiler::CompilerRevision;
    std::strncpy(header.generator, Common::g_shader_cache_version, sizeof(header.generator) - 1);
    return header;
}

std::vector<Entry> ReadEntries(std::FILE* file, bool& torn) {
    std::vector<Entry> entries;
    torn = false;
    RecordHeader record;
    while (true) {
        const std::size_t read = std::fread(&record, 1, sizeof(record), file);
        if (read == 0) {
            break;
        }
        if (read != sizeof(record) || record.type > Type::FragmentShader ||
            (record.size == 0) != (record.type == Type::VertexLink) || record.size > MaxBlobSize) {
            torn = true;
            break;
        }
        Entry entry{record.type, record.hash, record.source_hash, std::vector<u8>(record.size)};
        if (std::fread(entry.data.data(), 1, record.size, file) != record.size) {
            torn = true;
            break;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

bool WriteRecord(std::FILE* file, Type type, u64 hash, u64 source_hash, std::span<const u8> data) {
    const RecordHeader record{type, {}, static_cast<u32>(data.size()), hash, source_hash};
    return std::fwrite(&record, sizeof(record), 1, file) == 1 &&
           std::fwrite(data.data(), 1, data.size(), file) == data.size();
}

std::vector<Entry> Regenerate(std::vector<Entry> entries, bool keep_shaders, bool prefer_spirv) {
    std::unordered_map<u64, Entry*> old_vertex_shaders;
    std::unordered_map<u64, Entry*> old_fragment_shaders;
    if (keep_shaders) {
        for (Entry& entry : entries) {
            if (entry.type == Type::VertexShader) {
                old_vertex_shaders.emplace(entry.hash, &entry);
            } else if (entry.type == Type::FragmentShader) {
                old_fragment_shaders.emplace(entry.hash, &entry);
            }
        }
    }

    std::vector<Entry> result;
    const auto add = [&](Type input_type, Type shader_type, u64 hash, u64 source_hash,
                         std::vector<u8>& input, const auto& old_shaders, u64 old_hash) {
        result.push_back({input_type, hash, 0, std::move(input)});
        if (const auto it = old_shaders.find(old_hash);
            it != old_shaders.end() && it->second->source_hash == source_hash) {
            result.push_back({shader_type, hash, source_hash, std::move(it->second->data)});
        }
    };

    std::unordered_map<u64, u64> new_vertex_hashes;
    std::unordered_set<u64> seen_vertex;
    std::unordered_set<u64> seen_fragment;
    for (Entry& entry : entries) {
        if (entry.type == Type::VertexInput) {
            const auto source = GenerateVertexSource(entry.data);
            if (!source) {
                continue;
            }
            const u64 hash = HashSource(*source);
            new_vertex_hashes.emplace(entry.hash, hash);
            if (seen_vertex.insert(hash).second) {
                add(Type::VertexInput, Type::VertexShader, hash, hash, entry.data,
                    old_vertex_shaders, hash);
            }
        } else if (entry.type == Type::FragmentInput) {
            const auto input = FragmentInput::FromBytes(entry.data);
            if (!input) {
                continue;
            }
            const FragmentShaderKey key{*input};
            if (seen_fragment.insert(key.Hash()).second) {
                add(Type::FragmentInput, Type::FragmentShader, key.Hash(),
                    HashSource(key.Generate(prefer_spirv)), entry.data, old_fragment_shaders,
                    entry.hash);
            }
        }
    }
    for (const Entry& entry : entries) {
        if (entry.type != Type::VertexLink) {
            continue;
        }
        if (const auto it = new_vertex_hashes.find(entry.source_hash);
            it != new_vertex_hashes.end()) {
            result.push_back({Type::VertexLink, entry.hash, it->second, {}});
        }
    }
    return result;
}

} // namespace

ShaderDiskCache::~ShaderDiskCache() {
    Close();
}

std::vector<Entry> ShaderDiskCache::Open(u64 program_id, bool prefer_spirv) {
    Close();

    const std::string dir = FileUtil::GetUserPath(FileUtil::UserPath::ShaderDir) + "deko3d/";
    if (!FileUtil::CreateFullPath(dir)) {
        LOG_ERROR(Render, DEKO3D_NAME ": could not create shader cache directory {}", dir);
        return {};
    }
    const std::string path = fmt::format("{}{:016x}.bin", dir, program_id);
    const Header expected = MakeHeader();

    std::vector<Entry> entries;
    bool rewrite = true;
    if (std::FILE* existing = std::fopen(path.c_str(), "rb")) {
        Header header{};
        if (std::fread(&header, sizeof(header), 1, existing) != 1 ||
            header.magic != expected.magic || header.version != expected.version ||
            header.input_layout != expected.input_layout) {
            LOG_INFO(Render, DEKO3D_NAME ": discarding shader cache");
        } else {
            entries = ReadEntries(existing, rewrite);
            const bool same_compiler = header.compiler_revision == expected.compiler_revision;
            if (!same_compiler ||
                std::memcmp(header.generator, expected.generator, sizeof(header.generator)) != 0) {
                LOG_INFO(Render, DEKO3D_NAME ": regenerating shader cache from another build");
                entries = Regenerate(std::move(entries), same_compiler, prefer_spirv);
                rewrite = true;
            }
        }
        std::fclose(existing);
    }

    if (rewrite && !Rewrite(path, entries)) {
        LOG_ERROR(Render, DEKO3D_NAME ": could not write shader cache {}", path);
        return entries;
    }
    file = std::fopen(path.c_str(), "ab");
    if (file == nullptr) {
        LOG_ERROR(Render, DEKO3D_NAME ": could not open shader cache {}", path);
    }
    for (const Entry& entry : entries) {
        if (entry.type == Type::VertexInput || entry.type == Type::FragmentInput) {
            known_inputs.emplace(entry.type, entry.hash);
        }
    }
    return entries;
}

bool ShaderDiskCache::Rewrite(const std::string& path, std::span<const Entry> entries) {
    const std::string temp_path = path + ".tmp";
    std::FILE* const temp = std::fopen(temp_path.c_str(), "wb");
    if (temp == nullptr) {
        return false;
    }
    const Header header = MakeHeader();
    bool ok = std::fwrite(&header, sizeof(header), 1, temp) == 1;
    for (const Entry& entry : entries) {
        ok = ok && WriteRecord(temp, entry.type, entry.hash, entry.source_hash, entry.data);
    }
    ok = std::fclose(temp) == 0 && ok;
    if (!ok) {
        std::remove(temp_path.c_str());
        return false;
    }
    std::remove(path.c_str());
    return std::rename(temp_path.c_str(), path.c_str()) == 0;
}

void ShaderDiskCache::AppendInput(Type type, u64 hash, std::span<const u8> data) {
    if (file != nullptr && known_inputs.emplace(type, hash).second) {
        Append(type, hash, 0, data);
    }
}

void ShaderDiskCache::AppendShader(Type type, u64 hash, u64 source_hash,
                                   std::span<const u8> dksh) {
    if (!dksh.empty()) {
        Append(type, hash, source_hash, dksh);
    }
}

void ShaderDiskCache::AppendVertexLink(u64 config_hash, u64 source_hash) {
    Append(Type::VertexLink, config_hash, source_hash, {});
}

void ShaderDiskCache::Append(Type type, u64 hash, u64 source_hash, std::span<const u8> data) {
    if (file == nullptr || data.size() > MaxBlobSize) {
        return;
    }
    if (!WriteRecord(file, type, hash, source_hash, data)) {
        LOG_ERROR(Render, DEKO3D_NAME ": shader cache write failed");
        Close();
        return;
    }
    std::fflush(file);
}

void ShaderDiskCache::Close() {
    if (file != nullptr) {
        std::fclose(file);
        file = nullptr;
    }
    known_inputs.clear();
}

} // namespace Deko3D
