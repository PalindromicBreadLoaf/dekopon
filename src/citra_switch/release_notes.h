// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <string>

namespace SwitchFrontend {

struct ReleaseNotesResult {
    std::string notes; // The release body in Markdown.
    std::string error;
};

const char* CurrentVersion();

ReleaseNotesResult FetchReleaseNotes(const std::atomic<bool>* cancel = nullptr);

struct CachedReleaseNotes {
    std::string version;
    std::string notes;
};

CachedReleaseNotes LoadCachedReleaseNotes();
void CacheReleaseNotes(const std::string& version, const std::string& notes);

} // namespace SwitchFrontend
