// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace Deko3D {

struct DisplayDimensions {
    std::uint32_t width;
    std::uint32_t height;
};

/// The swapchain size for the current operation mode.
[[nodiscard]] DisplayDimensions QueryDisplayDimensions(bool high_refresh);

/// Switch 2 only. Asks for the 120 Hz mode.
bool SetHighRefreshRequested(bool requested, bool vsync);

[[nodiscard]] double QueryPresentRateHz();

} // namespace Deko3D
