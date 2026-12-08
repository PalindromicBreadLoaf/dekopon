// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace SwitchFrontend {

// Switch 2 (and soon to be Switch 1) builds are updated through hpak.
#ifdef __SWITCH2__
inline constexpr bool kSelfUpdateSupported = false;
#else
inline constexpr bool kSelfUpdateSupported = true;
#endif

enum class UpdateChannel {
    Stable,
    Prerelease,
};

struct UpdateRelease {
    std::string tag;
    std::string name;
    std::string download_url;
    std::string notes; // The release body in Markdown.
    std::string sha256;
    std::uint64_t size{};
    bool prerelease{};
};

enum class UpdateCheckStatus {
    Available,
    UpToDate,
    Error,
};

struct UpdateCheckResult {
    UpdateCheckStatus status{UpdateCheckStatus::Error};
    UpdateRelease release;
    // Notes of the release matching the running build, when GitHub still lists it.
    std::string current_notes;
    std::string error;
};

struct UpdateInstallResult {
    bool success{};
    std::string error;
    std::string backup_path;
};

using UpdateProgressCallback =
    std::function<void(std::uint64_t downloaded, std::uint64_t total)>;

// Version embedded in both the NACP and the updater's comparisons.
const char* CurrentVersion();

// Records argv[0] so the updater replaces the exact NRO the user launched.
void SetUpdaterExecutablePath(const std::string& path);
const std::string& GetUpdaterExecutablePath();

// Normalise strings against qualifiers
int CompareReleaseVersions(const std::string& lhs, const std::string& rhs);

// Queries the public GitHub Releases API for new verisons.
UpdateCheckResult CheckForUpdate(UpdateChannel channel,
                                 const std::atomic<bool>* cancel = nullptr);

// Downloads and verifies release into a temporary file beside executable_path, then replaces the
// running NRO.
UpdateInstallResult InstallUpdate(const UpdateRelease& release,
                                  const std::string& executable_path,
                                  UpdateProgressCallback progress);

struct CachedReleaseNotes {
    std::string tag;
    std::string notes;
};

// Notes are kept beside config.ini so the What's New card and the settings viewer work without
// a network connection.
CachedReleaseNotes LoadCachedReleaseNotes();
void CacheReleaseNotes(const std::string& tag, const std::string& notes);

} // namespace SwitchFrontend
