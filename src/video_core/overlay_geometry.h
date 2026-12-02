// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "common/common_types.h"

namespace Layout {
struct FramebufferLayout;
}

// Backend-agnostic geometry for the overlays
namespace VideoCore {

struct OverlayMenuState;

constexpr u32 OverlayFloatsPerVertex = 4;

struct OverlayBatch {
    std::array<float, 4> color;
    u32 first;
    u32 count;
};

struct OverlayGeometry {
    std::vector<float> vertices;
    std::vector<OverlayBatch> batches;

    bool Empty() const {
        return batches.empty();
    }
};

OverlayGeometry BuildFpsOverlay(const Layout::FramebufferLayout& layout, float game_fps);

OverlayGeometry BuildShaderNoticeOverlay(const Layout::FramebufferLayout& layout, u32 pending);

OverlayGeometry BuildToastOverlay(const Layout::FramebufferLayout& layout, std::string_view text);

OverlayGeometry BuildQuickMenuOverlay(const Layout::FramebufferLayout& layout,
                                      const OverlayMenuState& state);

} // namespace VideoCore
