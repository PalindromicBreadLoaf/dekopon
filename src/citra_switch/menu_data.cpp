// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <optional>
#include <unordered_map>

#include <sys/iosupport.h>
#include <sys/stat.h>

#include <fmt/format.h>

#include "citra_switch/config.h"
#include "citra_switch/menu_data.h"
#include "common/file_derived.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/string_util.h"
#include "common/zstd_compression.h"
#include "core/file_sys/cia_container.h"
#include "core/file_sys/ncch_container.h"
#include "core/file_sys/title_metadata.h"
#include "core/hle/service/am/am.h"
#include "core/hle/service/fs/archive.h"
#include "core/loader/loader.h"
#include "core/loader/smdh.h"
#include "core/system_titles.h"

namespace SwitchFrontend {

namespace {

constexpr std::uint64_t kTidHighMask = 0xFFFFFFFF00000000ULL;
constexpr std::uint64_t kTidHighApplication = 0x0004000000000000ULL;
constexpr std::uint64_t kTidHighDemo = 0x0004000200000000ULL;
constexpr std::uint64_t kTidHighUpdate = 0x0004000E00000000ULL;
constexpr std::uint64_t kTidHighDlc = 0x0004008C00000000ULL;
constexpr std::uint64_t kTidHighSystemApplication = 0x0004001000000000ULL;

// These boot an empty program which crashes immediately
constexpr std::array<std::uint64_t, 4> kHiddenTitles{
    0x000400102002C800ULL,
    0x000400102002CF00ULL,
    0x000400102002D000ULL,
    0x000400102002D700ULL,
};

// Don't scan updates/dlcs into the library window.
constexpr std::array<std::uint64_t, 2> kLibraryTidHighs{kTidHighApplication, kTidHighDemo};

// The per-backend cache subdirectories of the shader directory.
constexpr std::array<const char*, 3> kShaderCacheDirs{"vulkan", "opengl", "deko3d"};

std::string ShaderCacheDir(const char* backend) {
    return FileUtil::GetUserPath(FileUtil::UserPath::ShaderDir) + backend;
}

std::uint64_t DirectorySize(const std::string& directory) {
    FileUtil::FSTEntry root;
    FileUtil::ScanDirectoryTree(directory, root, 8);
    std::vector<FileUtil::FSTEntry> files;
    FileUtil::GetAllFilesFromNestedEntries(root, files);

    std::uint64_t total = 0;
    for (const FileUtil::FSTEntry& file : files) {
        total += file.size;
    }
    return total;
}

// Decode game icons
std::uint32_t Rgb565ToRgba8888(std::uint16_t c) {
    const std::uint32_t r5 = (c >> 11) & 0x1F;
    const std::uint32_t g6 = (c >> 5) & 0x3F;
    const std::uint32_t b5 = c & 0x1F;
    const std::uint32_t r = (r5 << 3) | (r5 >> 2);
    const std::uint32_t g = (g6 << 2) | (g6 >> 4);
    const std::uint32_t b = (b5 << 3) | (b5 >> 2);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

// Trims a UTF-16 title into a single clean UTF-8 line.
std::string CleanTitle(const std::array<char16_t, 0x80>& raw) {
    std::u16string u16{raw.data(),
                       std::char_traits<char16_t>::length(raw.data()) > raw.size()
                           ? raw.size()
                           : std::char_traits<char16_t>::length(raw.data())};
    std::string out = Common::UTF16ToUTF8(u16);
    for (char& ch : out) {
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            ch = ' ';
        }
    }
    // Collapse the runs of spaces the newline replacement leaves.
    std::string collapsed;
    collapsed.reserve(out.size());
    bool prev_space = false;
    for (char ch : out) {
        const bool space = ch == ' ';
        if (space && prev_space) {
            continue;
        }
        collapsed.push_back(ch);
        prev_space = space;
    }
    while (!collapsed.empty() && collapsed.back() == ' ') {
        collapsed.pop_back();
    }
    return collapsed;
}

void FillFromSmdh(GameEntry& entry, const Loader::SMDH& smdh) {
    using Language = Loader::SMDH::TitleLanguage;
    const auto title = CleanTitle(smdh.GetLongTitle(Language::English));
    if (!title.empty()) {
        entry.title = title;
    }
    const auto& pub = smdh.titles[static_cast<std::size_t>(Language::English)].publisher;
    entry.publisher = Common::UTF16ToUTF8(std::u16string{pub.data(),
        std::char_traits<char16_t>::length(pub.data())});

    const std::vector<u16> icon = smdh.GetIcon(true);
    if (icon.size() == 48 * 48) {
        entry.icon_size = 48;
        entry.icon.resize(icon.size());
        std::transform(icon.begin(), icon.end(), entry.icon.begin(), Rgb565ToRgba8888);
    }
}

std::string ReadProductCode(const std::string& path) {
    FileSys::NCCHContainer ncch(path);
    if (ncch.LoadHeader() != Loader::ResultStatus::Success) {
        return {};
    }
    const auto& raw = ncch.ncch_header.product_code;
    std::string code{reinterpret_cast<const char*>(raw), sizeof(raw)};
    code.resize(std::strlen(code.c_str()));
    return code;
}

// Reads one candidate file into a GameEntry, or returns false if it isn't a title.
// `fallback_title` names the entry when there is no SMDH to read a long title out of.
bool TryLoad(const std::string& path, const std::string& fallback_title, GameEntry& entry) {
    std::unique_ptr<Loader::AppLoader> loader = Loader::GetLoader(path);
    if (!loader) {
        return false;
    }
    bool is_executable = false;
    if (loader->IsExecutable(is_executable) != Loader::ResultStatus::Success || !is_executable) {
        return false;
    }

    entry.path = path;
    entry.title = fallback_title;
    entry.file_type = Loader::GetFileTypeString(loader->GetFileType(), loader->IsFileCompressed());
    entry.insertable = loader->GetFileType() == Loader::FileType::CCI;
    loader->ReadProgramId(entry.program_id);
    if (loader->GetFileType() != Loader::FileType::THREEDSX &&
        loader->GetFileType() != Loader::FileType::ELF) {
        entry.product_code = ReadProductCode(path);
    }

    std::vector<u8> smdh_buffer;
    const Loader::ResultStatus icon_result = loader->ReadIcon(smdh_buffer, true);
    if (icon_result == Loader::ResultStatus::ErrorEncrypted) {
        entry.encrypted = true;
    } else if (icon_result == Loader::ResultStatus::Success &&
               Loader::IsValidSMDH(smdh_buffer)) {
        Loader::SMDH smdh;
        std::memcpy(&smdh, smdh_buffer.data(), sizeof(Loader::SMDH));
        FillFromSmdh(entry, smdh);
    }
    return true;
}

class ScanCache {
public:
    struct Record {
        std::uint64_t size{};
        std::int64_t mtime{};
        bool is_title{};
        GameEntry entry;
    };

    void Load() {
        records.clear();
        std::string data;
        if (FileUtil::ReadFileToString(false, Path(), data) < sizeof(u32) * 2) {
            return;
        }
        Reader reader{data};
        if (reader.U32() != Magic || reader.U32() != Version) {
            return;
        }
        const u32 count = reader.U32();
        for (u32 i = 0; i < count && reader.ok; ++i) {
            std::string path = reader.String();
            Record record;
            record.size = reader.U64();
            record.mtime = static_cast<std::int64_t>(reader.U64());
            record.is_title = reader.U8() != 0;
            if (record.is_title) {
                GameEntry& e = record.entry;
                e.path = path;
                e.title = reader.String();
                e.publisher = reader.String();
                e.file_type = reader.String();
                e.insertable = reader.U8() != 0;
                e.program_id = reader.U64();
                e.product_code = reader.String();
                e.icon_size = static_cast<int>(reader.U32());
                const u32 icon_texels = reader.U32();
                if (icon_texels > 64 * 64 || !reader.Has(icon_texels * sizeof(u32))) {
                    reader.ok = false;
                    break;
                }
                e.icon.resize(icon_texels);
                reader.Bytes(e.icon.data(), icon_texels * sizeof(u32));
            }
            if (reader.ok) {
                records.emplace(std::move(path), std::move(record));
            }
        }
        if (!reader.ok) {
            records.clear();
        }
    }

    bool TryLoadCached(const std::string& path, const std::string& fallback_title,
                       GameEntry& entry) {
        struct stat info;
        if (stat(path.c_str(), &info) != 0) {
            return TryLoad(path, fallback_title, entry);
        }
        const std::uint64_t size = static_cast<std::uint64_t>(info.st_size);
        const std::int64_t mtime = static_cast<std::int64_t>(info.st_mtime);

        if (const auto it = records.find(path);
            it != records.end() && it->second.size == size && it->second.mtime == mtime) {
            seen.emplace(path, it->second);
            ++hits;
            if (!it->second.is_title) {
                return false;
            }
            entry = it->second.entry;
            return true;
        }

        ++misses;
        const bool is_title = TryLoad(path, fallback_title, entry);
        if (is_title && !entry.encrypted) {
            seen.emplace(path, Record{size, mtime, true, entry});
            dirty = true;
        } else if (!is_title && !Loader::GetLoader(path)) {
            seen.emplace(path, Record{size, mtime, false, {}});
            dirty = true;
        }
        return is_title;
    }

    void Save() {
        if (!dirty && seen.size() == records.size()) {
            return;
        }
        std::string data;
        Writer writer{data};
        writer.U32(Magic);
        writer.U32(Version);
        writer.U32(static_cast<u32>(seen.size()));
        for (const auto& [path, record] : seen) {
            writer.String(path);
            writer.U64(record.size);
            writer.U64(static_cast<std::uint64_t>(record.mtime));
            writer.U8(record.is_title);
            if (record.is_title) {
                const GameEntry& e = record.entry;
                writer.String(e.title);
                writer.String(e.publisher);
                writer.String(e.file_type);
                writer.U8(e.insertable);
                writer.U64(e.program_id);
                writer.String(e.product_code);
                writer.U32(static_cast<u32>(e.icon_size));
                writer.U32(static_cast<u32>(e.icon.size()));
                writer.Bytes(e.icon.data(), e.icon.size() * sizeof(u32));
            }
        }
        const std::string path = Path();
        FileUtil::CreateFullPath(path);
        const std::string temp = path + ".tmp";
        if (FileUtil::WriteStringToFile(false, temp, data) != data.size() ||
            (FileUtil::Exists(path) && !FileUtil::Delete(path)) || !FileUtil::Rename(temp, path)) {
            LOG_ERROR(Frontend, "Failed to write the game list cache {}", path);
            FileUtil::Delete(temp);
        }
    }

private:
    static constexpr u32 Magic = 0x4C47'4B44; // "DKGL"
    static constexpr u32 Version = 1;

    static std::string Path() {
        return GetActiveUserDir() + "cache/game_list.bin";
    }

    struct Reader {
        const std::string& data;
        std::size_t pos = 0;
        bool ok = true;

        bool Has(std::size_t n) {
            ok = ok && data.size() - pos >= n;
            return ok;
        }
        void Bytes(void* out, std::size_t n) {
            if (Has(n)) {
                std::memcpy(out, data.data() + pos, n);
                pos += n;
            }
        }
        template <typename T>
        T Read() {
            T value{};
            Bytes(&value, sizeof(T));
            return value;
        }
        u8 U8() { return Read<u8>(); }
        u32 U32() { return Read<u32>(); }
        u64 U64() { return Read<u64>(); }
        std::string String() {
            const u32 length = U32();
            if (!Has(length)) {
                return {};
            }
            std::string out = data.substr(pos, length);
            pos += length;
            return out;
        }
    };

    struct Writer {
        std::string& data;

        void Bytes(const void* in, std::size_t n) {
            data.append(static_cast<const char*>(in), n);
        }
        void U8(u8 v) { Bytes(&v, sizeof(v)); }
        void U32(u32 v) { Bytes(&v, sizeof(v)); }
        void U64(u64 v) { Bytes(&v, sizeof(v)); }
        void String(const std::string& v) {
            U32(static_cast<u32>(v.size()));
            Bytes(v.data(), v.size());
        }
    };

    std::unordered_map<std::string, Record> records;
    std::unordered_map<std::string, Record> seen;
    bool dirty = false;

public:
    u32 hits = 0;
    u32 misses = 0;
};

void ScanDirectory(const std::string& directory, std::vector<GameEntry>& out, int depth,
                   bool recursive, ScanCache& cache) {
    if (depth > 4) {
        return;
    }
    FileUtil::ForeachDirectoryEntry(
        nullptr, directory,
        [&out, depth, recursive, &cache](u64*, const std::string& dir,
                                         const std::string& virtual_name) {
            const std::string path = dir + virtual_name;
            if (FileUtil::IsDirectory(path)) {
                if (recursive) {
                    ScanDirectory(path + '/', out, depth + 1, recursive, cache);
                }
                return true;
            }
            GameEntry entry;
            if (cache.TryLoadCached(path, std::string{FileUtil::GetFilename(path)}, entry)) {
                out.push_back(std::move(entry));
            }
            return true;
        });
}

// Parses a title tree folder name ("00053f00") into the low word of a title ID.
bool ParseTidLow(const std::string& name, std::uint32_t& out) {
    if (name.size() != 8) {
        return false;
    }
    std::uint32_t value = 0;
    for (const char c : name) {
        int digit;
        if (c >= '0' && c <= '9') {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        } else {
            return false;
        }
        value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    out = value;
    return true;
}

void AddInstalledTitle(Service::FS::MediaType media, std::uint64_t tid,
                       std::vector<GameEntry>& out, ScanCache& cache) {
    const std::string content = Service::AM::GetTitleContentPath(media, tid);
    if (content.empty() || !FileUtil::Exists(content)) {
        return;
    }
    GameEntry entry;
    if (!cache.TryLoadCached(content, fmt::format("{:016X}", tid), entry)) {
        return;
    }
    entry.installed = true;
    if (entry.program_id == 0) {
        entry.program_id = tid;
    }
    out.push_back(std::move(entry));
}

// Adds the titles under one title-high folder of a media's title tree.
void ScanInstalledHigh(Service::FS::MediaType media, std::uint64_t high,
                       std::vector<GameEntry>& out, ScanCache& cache) {
    const std::string dir =
        fmt::format("{}{:08x}/", Service::AM::GetMediaTitlePath(media), high >> 32);
    FileUtil::ForeachDirectoryEntry(
        nullptr, dir,
        [&out, media, high, &cache](u64*, const std::string& parent, const std::string& virtual_name) {
            if (!FileUtil::IsDirectory(parent + virtual_name)) {
                return true;
            }
            std::uint32_t low = 0;
            if (!ParseTidLow(virtual_name, low)) {
                return true;
            }
            AddInstalledTitle(media, high | low, out, cache);
            return true;
        });
}

// Adds the titles installed on the emulated SD card, plus the launchable system applications
// on the emulated NAND
void ScanInstalled(std::vector<GameEntry>& out, ScanCache& cache) {
    for (const std::uint64_t high : kLibraryTidHighs) {
        ScanInstalledHigh(Service::FS::MediaType::SDMC, high, out, cache);
    }
    ScanInstalledHigh(Service::FS::MediaType::NAND, kTidHighSystemApplication, out, cache);

    std::uint64_t previous_tid = 0;
    for (u32 region = 0; region < Core::NUM_SYSTEM_TITLE_REGIONS; ++region) {
        const std::uint64_t tid = Core::GetHomeMenuTitleId(region);
        if (tid != previous_tid) {
            const std::size_t count = out.size();
            AddInstalledTitle(Service::FS::MediaType::NAND, tid, out, cache);
            if (out.size() != count) {
                out.back().title = "HOME Menu";
            }
        }
        previous_tid = tid;
    }
}

// Reads a CIA's header and TMD
bool ReadCiaEntry(const std::string& path, CiaEntry& entry) {
    std::unique_ptr<FileUtil::IOFileBase> file = std::make_unique<FileUtil::IOFile>(path, "rb");
    if (!file->IsOpen()) {
        return false;
    }
    entry.compressed = FileUtil::Z3DSReadIOFile::GetUnderlyingFileMagic(file.get()) != std::nullopt;
    if (entry.compressed) {
        file = std::make_unique<FileUtil::Z3DSReadIOFile>(std::move(file));
    }

    std::vector<u8> header(FileSys::CIA_HEADER_SIZE);
    if (file->ReadBytes(header.data(), header.size()) != header.size()) {
        return false;
    }
    FileSys::CIAContainer container;
    if (container.LoadHeader(header) != Loader::ResultStatus::Success) {
        return false;
    }

    std::vector<u8> tmd(container.GetTitleMetadataSize());
    if (file->ReadAtBytes(tmd.data(), tmd.size(), container.GetTitleMetadataOffset()) !=
            tmd.size() ||
        container.LoadTitleMetadata(tmd) != Loader::ResultStatus::Success) {
        return false;
    }

    entry.program_id = container.GetTitleMetadata().GetTitleID();
    entry.kind = ClassifyTitle(entry.program_id);
    entry.version = container.GetTitleMetadata().GetTitleVersion();
    return true;
}

struct InstalledTmd {
    std::uint16_t version{};
    int content_count{};
};

// For GM9-made CIAs that don't carry proper version data
std::uint16_t RemasterVersion(std::uint64_t tid) {
    FileSys::NCCHContainer ncch(
        Service::AM::GetTitleContentPath(Service::AM::GetTitleMediaType(tid), tid));
    if (ncch.Load() != Loader::ResultStatus::Success || !ncch.HasExHeader()) {
        return 0;
    }
    u16_le remaster;
    std::memcpy(&remaster, ncch.exheader_header.codeset_info.flags.remaster_version,
                sizeof(remaster));
    return static_cast<std::uint16_t>((remaster << 10) & 0xFC00);
}

// Reads the TMD of `tid`, or nothing if that title isn't installed.
std::optional<InstalledTmd> ReadInstalledTmd(std::uint64_t tid) {
    FileSys::TitleMetadata tmd;
    const std::string path =
        Service::AM::GetTitleMetadataPath(Service::AM::GetTitleMediaType(tid), tid);
    if (tmd.Load(path) != Loader::ResultStatus::Success) {
        return std::nullopt;
    }
    InstalledTmd installed{tmd.GetTitleVersion(), static_cast<int>(tmd.GetContentCount())};
    if (installed.version == 0) {
        installed.version = RemasterVersion(tid);
    }
    return installed;
}

// The files directly under `directory` carrying one of `extensions`, sorted by name.
std::vector<FileEntry> ListFilesByExtension(const std::string& directory,
                                            std::initializer_list<const char*> extensions) {
    std::vector<FileEntry> out;
    FileUtil::ForeachDirectoryEntry(
        nullptr, directory,
        [&out, &extensions](u64*, const std::string& dir, const std::string& virtual_name) {
            const std::string path = dir + virtual_name;
            if (FileUtil::IsDirectory(path)) {
                return true;
            }
            std::string extension;
            Common::SplitPath(path, nullptr, nullptr, &extension);
            extension = Common::ToLower(extension);
            for (const char* wanted : extensions) {
                if (extension == wanted) {
                    out.push_back({virtual_name, path});
                    break;
                }
            }
            return true;
        });
    std::sort(out.begin(), out.end(), [](const FileEntry& a, const FileEntry& b) {
        return Common::ToLower(a.name) < Common::ToLower(b.name);
    });
    return out;
}

} // namespace

TitleKind ClassifyTitle(std::uint64_t program_id) {
    switch (program_id & kTidHighMask) {
    case kTidHighApplication:
        return TitleKind::Application;
    case kTidHighDemo:
        return TitleKind::Demo;
    case kTidHighUpdate:
        return TitleKind::Update;
    case kTidHighDlc:
        return TitleKind::AddOnContent;
    default:
        break;
    }
    // Everything the emulated NAND holds.
    return Service::AM::GetTitleMediaType(program_id) == Service::FS::MediaType::NAND
               ? TitleKind::System
               : TitleKind::Other;
}

const char* TitleKindName(TitleKind kind) {
    switch (kind) {
    case TitleKind::Application:
        return "Game";
    case TitleKind::Demo:
        return "Demo";
    case TitleKind::Update:
        return "Update";
    case TitleKind::AddOnContent:
        return "DLC";
    case TitleKind::System:
        return "System";
    default:
        return "Other";
    }
}

std::string FormatTitleVersion(std::uint16_t version) {
    return fmt::format("v{}.{}.{} ({})", (version >> 10) & 0x3F, (version >> 4) & 0x3F,
                       version & 0xF, version);
}

std::string FormatSize(std::uint64_t bytes) {
    constexpr std::array<const char*, 4> units{"B", "KB", "MB", "GB"};
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < units.size()) {
        value /= 1024.0;
        ++unit;
    }
    return unit == 0 ? fmt::format("{:.0f} {}", value, units[unit])
                     : fmt::format("{:.1f} {}", value, units[unit]);
}

std::uint64_t GetShaderCacheSize() {
    std::uint64_t total = 0;
    for (const char* backend : kShaderCacheDirs) {
        total += DirectorySize(ShaderCacheDir(backend));
    }
    return total;
}

std::uint64_t ClearShaderCache() {
    std::uint64_t freed = 0;
    for (const char* backend : kShaderCacheDirs) {
        const std::string dir = ShaderCacheDir(backend);
        if (!FileUtil::IsDirectory(dir)) {
            continue;
        }
        const std::uint64_t size = DirectorySize(dir);
        if (FileUtil::DeleteDirRecursively(dir)) {
            freed += size;
        } else {
            LOG_ERROR(Frontend, "Failed to delete shader cache directory {}", dir);
        }
    }
    return freed;
}

TitleDetails GetTitleDetails(const GameEntry& entry) {
    TitleDetails details;
    details.program_id = entry.program_id;
    details.kind = ClassifyTitle(entry.program_id);
    if (entry.program_id == 0) {
        return details;
    }

    if (entry.installed) {
        if (const std::optional<InstalledTmd> tmd = ReadInstalledTmd(entry.program_id)) {
            details.has_base_version = true;
            details.base_version = tmd->version;
        }
    }
    if (details.kind != TitleKind::Application && details.kind != TitleKind::Demo) {
        return details;
    }

    // The loader keys the update off the base title's low word.
    const std::uint64_t low = entry.program_id & 0xFFFFFFFFULL;
    if (const std::optional<InstalledTmd> tmd = ReadInstalledTmd(kTidHighUpdate | low)) {
        details.has_update = true;
        details.update_version = tmd->version;
    }
    if (const std::optional<InstalledTmd> tmd = ReadInstalledTmd(kTidHighDlc | low)) {
        details.has_dlc = true;
        details.dlc_contents = tmd->content_count;
    }
    return details;
}

bool GetInstalledVersion(std::uint64_t program_id, std::uint16_t& version) {
    const std::optional<InstalledTmd> tmd = ReadInstalledTmd(program_id);
    if (!tmd) {
        return false;
    }
    version = tmd->version;
    return true;
}

std::vector<CiaEntry> ListCiaFiles(const std::string& directory) {
    std::vector<CiaEntry> out;
    FileUtil::ForeachDirectoryEntry(
        nullptr, directory,
        [&out](u64*, const std::string& dir, const std::string& virtual_name) {
            const std::string path = dir + virtual_name;
            std::string extension;
            Common::SplitPath(path, nullptr, nullptr, &extension);
            extension = Common::ToLower(extension);
            if ((extension != ".cia" && extension != ".zcia") || FileUtil::IsDirectory(path)) {
                return true;
            }
            CiaEntry entry;
            entry.name = virtual_name;
            entry.path = path;
            entry.size = FileUtil::GetSize(path);
            entry.readable = ReadCiaEntry(path, entry);
            out.push_back(std::move(entry));
            return true;
        });
    std::sort(out.begin(), out.end(), [](const CiaEntry& a, const CiaEntry& b) {
        return Common::ToLower(a.name) < Common::ToLower(b.name);
    });
    return out;
}

std::vector<FileEntry> ListAmiiboFiles() {
    return ListFilesByExtension(GetActiveUserDir() + "amiibo/", {".bin"});
}

std::vector<FileEntry> ListCameraImages() {
    return ListFilesByExtension(GetActiveUserDir() + "camera/", {".png", ".jpg", ".jpeg"});
}

InstallResult InstallCia(const std::string& path,
                         const std::function<void(std::size_t, std::size_t)>& progress) {
    const Service::AM::InstallStatus status = Service::AM::InstallCIA(
        path, [&progress](std::size_t written, std::size_t total) {
            if (progress) {
                progress(written, total);
            }
        });
    switch (status) {
    case Service::AM::InstallStatus::Success:
        return InstallResult::Success;
    case Service::AM::InstallStatus::ErrorFileNotFound:
        return InstallResult::FileNotFound;
    case Service::AM::InstallStatus::ErrorFailedToOpenFile:
        return InstallResult::FailedToOpen;
    case Service::AM::InstallStatus::ErrorAborted:
        return InstallResult::Aborted;
    case Service::AM::InstallStatus::ErrorEncrypted:
        return InstallResult::Encrypted;
    default:
        return InstallResult::Invalid;
    }
}

const char* InstallResultText(InstallResult result) {
    switch (result) {
    case InstallResult::Success:
        return "Installed";
    case InstallResult::FileNotFound:
        return "File not found";
    case InstallResult::FailedToOpen:
        return "Couldn't open the file";
    case InstallResult::Aborted:
        return "Install aborted";
    case InstallResult::Encrypted:
        return "CIA is encrypted. Please decrypt it or add aes_keys.txt";
    default:
        return "Not a valid CIA";
    }
}

std::vector<GameEntry> ScanGames() {
    const SwitchPaths& paths = GetPaths();
    FileUtil::CreateFullPath(paths.roms_dir);

    const auto start = std::chrono::steady_clock::now();
    ScanCache cache;
    cache.Load();
    std::vector<GameEntry> games;
    ScanDirectory(paths.roms_dir, games, 0, paths.scan_recursive, cache);
    // Only scan second dir when present.
    if (!paths.roms_dir_2.empty() && paths.roms_dir_2 != paths.roms_dir &&
        FileUtil::IsDirectory(paths.roms_dir_2)) {
        ScanDirectory(paths.roms_dir_2, games, 0, paths.scan_recursive, cache);
    }
    ScanInstalled(games, cache);
    std::erase_if(games, [](const GameEntry& game) {
        return std::ranges::find(kHiddenTitles, game.program_id) != kHiddenTitles.end();
    });
    cache.Save();
    LOG_INFO(Frontend, "Scanned {} games in {} ms ({} files from cache, {} opened)", games.size(),
             std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - start)
                 .count(),
             cache.hits, cache.misses);

    std::sort(games.begin(), games.end(), [](const GameEntry& a, const GameEntry& b) {
        return Common::ToLower(a.title) < Common::ToLower(b.title);
    });
    return games;
}

std::vector<DirEntry> ListDevices() {
    std::vector<DirEntry> out;
    for (int i = 0; i < STD_MAX; ++i) {
        const devoptab_t* device = devoptab_list[i];
        if (device == nullptr || device->name == nullptr) {
            continue;
        }
        // The table also holds the console and the std streams, which have no browsable root.
        const std::string root = std::string{device->name} + ":/";
        if (!FileUtil::IsDirectory(root)) {
            continue;
        }
        out.push_back(DirEntry{std::string{device->name} + ':', root});
    }
    std::sort(out.begin(), out.end(), [](const DirEntry& a, const DirEntry& b) {
        return Common::ToLower(a.name) < Common::ToLower(b.name);
    });
    return out;
}

std::vector<DirEntry> ListSubdirectories(const std::string& directory) {
    std::vector<DirEntry> out;
    FileUtil::ForeachDirectoryEntry(
        nullptr, directory,
        [&out](u64*, const std::string& dir, const std::string& virtual_name) {
            const std::string path = dir + virtual_name;
            if (FileUtil::IsDirectory(path)) {
                out.push_back(DirEntry{virtual_name, path + '/'});
            }
            return true;
        });
    std::sort(out.begin(), out.end(), [](const DirEntry& a, const DirEntry& b) {
        return Common::ToLower(a.name) < Common::ToLower(b.name);
    });
    return out;
}

std::vector<FileEntry> ListFilesIn(const std::string& directory) {
    std::vector<FileEntry> out;
    FileUtil::ForeachDirectoryEntry(
        nullptr, directory,
        [&out](u64*, const std::string& dir, const std::string& virtual_name) {
            const std::string path = dir + virtual_name;
            if (!FileUtil::IsDirectory(path)) {
                out.push_back({virtual_name, path});
            }
            return true;
        });
    std::sort(out.begin(), out.end(), [](const FileEntry& a, const FileEntry& b) {
        return Common::ToLower(a.name) < Common::ToLower(b.name);
    });
    return out;
}

std::string ParentDirectory(const std::string& directory) {
    if (directory.size() <= 1) {
        return "";
    }
    // Skip the trailing '/' so the search lands on the separator above it.
    const std::size_t sep = directory.find_last_of('/', directory.size() - 2);
    if (sep == std::string::npos) {
        return "";
    }
    return directory.substr(0, sep + 1);
}

bool EnsureDirectory(const std::string& directory) {
    return FileUtil::CreateFullPath(directory) && FileUtil::IsDirectory(directory);
}

bool DirectoryExists(const std::string& directory) {
    return !directory.empty() && FileUtil::IsDirectory(directory);
}

} // namespace SwitchFrontend
