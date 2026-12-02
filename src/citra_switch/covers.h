// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

// Box art from GameTDB (thank you!).
// These are cached on the SD card under <user dir>/cache/covers/.
namespace SwitchFrontend::Covers {

// The GameTDB ID ("AKDE") of a product code ("CTR-P-AKDE").
std::string GameTdbId(const std::string& product_code);

std::string CachedCoverPath(const std::string& id);

bool IsResolved(const std::string& id);

enum class FetchResult {
    Downloaded,
    NotFound,
    NetworkError,
    Cancelled,
};

FetchResult Fetch(const std::string& id, const std::atomic<bool>& cancel);

std::uint64_t ClearCache();

} // namespace SwitchFrontend::Covers
