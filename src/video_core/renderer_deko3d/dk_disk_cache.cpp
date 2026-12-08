// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstring>
#include <string>
#include <fmt/format.h>
#include "common/deko3d_name.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/scm_rev.h"
#include "video_core/renderer_deko3d/dk_disk_cache.h"

namespace Deko3D {
namespace {

constexpr u32 Magic = 0x3143'4B44; // "DKC1"
constexpr u32 FormatVersion = 4;
// Far beyond any real shader; a larger size means the record is corrupt.
constexpr u32 MaxBlobSize = 1u << 20;

struct Header {
    u32 magic;
    u32 version;
    char generator[64];
};

struct RecordHeader {
    u8 stage;
    u8 padding[3];
    u32 size;
    u64 hash;
};
static_assert(sizeof(RecordHeader) == 16);

Header MakeHeader() {
    Header header{};
    header.magic = Magic;
    header.version = FormatVersion;
    std::strncpy(header.generator, Common::g_shader_cache_version, sizeof(header.generator) - 1);
    return header;
}

std::vector<ShaderDiskCache::Entry> ReadEntries(std::FILE* file, bool& torn) {
    std::vector<ShaderDiskCache::Entry> entries;
    torn = false;
    RecordHeader record;
    while (true) {
        const std::size_t read = std::fread(&record, 1, sizeof(record), file);
        if (read == 0) {
            break;
        }
        if (read != sizeof(record) || record.stage > 1 || record.size == 0 ||
            record.size > MaxBlobSize) {
            torn = true;
            break;
        }
        ShaderDiskCache::Entry entry{static_cast<ShaderDiskCache::Stage>(record.stage),
                                     record.hash, std::vector<u8>(record.size)};
        if (std::fread(entry.dksh.data(), 1, record.size, file) != record.size) {
            torn = true;
            break;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

bool WriteRecord(std::FILE* file, ShaderDiskCache::Stage stage, u64 hash,
                 std::span<const u8> dksh) {
    const RecordHeader record{static_cast<u8>(stage), {}, static_cast<u32>(dksh.size()), hash};
    return std::fwrite(&record, sizeof(record), 1, file) == 1 &&
           std::fwrite(dksh.data(), 1, dksh.size(), file) == dksh.size();
}

} // namespace

ShaderDiskCache::~ShaderDiskCache() {
    Close();
}

std::vector<ShaderDiskCache::Entry> ShaderDiskCache::Open(u64 program_id) {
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
        const bool header_ok = std::fread(&header, sizeof(header), 1, existing) == 1 &&
                               std::memcmp(&header, &expected, sizeof(header)) == 0;
        if (header_ok) {
            bool torn = false;
            entries = ReadEntries(existing, torn);
            rewrite = torn;
        } else {
            LOG_INFO(Render, DEKO3D_NAME ": discarding shader cache from another shader generator");
        }
        std::fclose(existing);
    }

    if (rewrite) {
        file = std::fopen(path.c_str(), "wb");
        bool ok = file != nullptr && std::fwrite(&expected, sizeof(expected), 1, file) == 1;
        for (const Entry& entry : entries) {
            ok = ok && WriteRecord(file, entry.stage, entry.hash, entry.dksh);
        }
        if (!ok) {
            LOG_ERROR(Render, DEKO3D_NAME ": could not write shader cache {}", path);
            Close();
            return entries;
        }
        std::fflush(file);
    } else {
        file = std::fopen(path.c_str(), "ab");
        if (file == nullptr) {
            LOG_ERROR(Render, DEKO3D_NAME ": could not open shader cache {}", path);
        }
    }
    return entries;
}

void ShaderDiskCache::Append(Stage stage, u64 hash, std::span<const u8> dksh) {
    if (file == nullptr || dksh.empty() || dksh.size() > MaxBlobSize) {
        return;
    }
    if (!WriteRecord(file, stage, hash, dksh)) {
        LOG_ERROR(Render, DEKO3D_NAME ": shader cache write failed, disabling it");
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
}

} // namespace Deko3D
