// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <cmath>

#include "common/file_util.h"
#include "common/settings.h"
#include "core/3ds.h"
#include "video_core/frame_generation.h"

namespace VideoCore {

namespace {

constexpr u32 kWindowVBlanks = 60;

constexpr double kGuestRefreshHz = 60.0;

constexpr double kEngageMargin = 1.4;
constexpr double kDisengageMargin = 1.6;

constexpr double kPresentCapHz = 60.0;
constexpr double kHighRefreshPresentCapHz = 120.0;

std::atomic<u32> guest_frames{};
std::atomic<u32> guest_vblanks{};
std::atomic<FrameGenerationState> published_state{FrameGenerationState::Off};
std::atomic<u32> published_multiplier{};

u32 window_frames{};
u32 window_vblanks{};
bool classified{};
u32 active_multiplier{};
std::atomic<double> display_refresh_hz{};

u32 FitMultiplier(double ratio, double cap, u32 ceiling, u32 current) {
    for (u32 multiplier = ceiling; multiplier >= 2; --multiplier) {
        const double budget = cap / (kGuestRefreshHz * multiplier);
        const double margin = multiplier == current ? kDisengageMargin : kEngageMargin;
        if (ratio < budget * margin) {
            return multiplier;
        }
    }
    return 0;
}

} // Anonymous namespace

const char* FrameGenerationStateName(FrameGenerationState state) {
    switch (state) {
    case FrameGenerationState::Waiting:
        return "Waiting";
    case FrameGenerationState::Bypassed:
        return "Bypassed";
    case FrameGenerationState::Active:
        return "Active";
    case FrameGenerationState::Unavailable:
        return "Unavailable";
    case FrameGenerationState::Preparing:
        return "Preparing";
    case FrameGenerationState::Off:
        break;
    }
    return "Off";
}

void CountGuestFrame() {
    guest_frames.fetch_add(1, std::memory_order_relaxed);
}

void CountGuestVBlank() {
    guest_vblanks.fetch_add(1, std::memory_order_relaxed);
}

void SetDisplayRefreshHz(double hz) {
    display_refresh_hz.store(hz, std::memory_order_relaxed);
}

FrameGenerationDecision UpdateFrameGenerationGate() {
    const u32 frames = guest_frames.load(std::memory_order_relaxed);
    const u32 vblanks = guest_vblanks.load(std::memory_order_relaxed);

    if (!Settings::values.use_frame_generation.GetValue()) {
        window_frames = frames;
        window_vblanks = vblanks;
        classified = false;
        active_multiplier = 0;
        return {};
    }

    const u32 elapsed = vblanks - window_vblanks;
    if (elapsed >= kWindowVBlanks) {
        double cap = display_refresh_hz.load(std::memory_order_relaxed);
        if (cap <= 0.0) {
            cap = Settings::values.frame_generation_high_refresh.GetValue()
                      ? kHighRefreshPresentCapHz
                      : kPresentCapHz;
        }
        const double ratio = static_cast<double>(frames - window_frames) / elapsed;
        active_multiplier =
            FitMultiplier(ratio, cap, Settings::values.frame_generation_multiplier.GetValue(),
                          active_multiplier);
        classified = true;
        window_frames = frames;
        window_vblanks = vblanks;
    }

    if (!classified) {
        return {FrameGenerationState::Waiting, 0};
    }
    if (active_multiplier == 0) {
        return {FrameGenerationState::Bypassed, 0};
    }
    return {FrameGenerationState::Active, active_multiplier};
}

void PublishFrameGenerationDecision(const FrameGenerationDecision& decision) {
    published_state.store(decision.state, std::memory_order_relaxed);
    published_multiplier.store(decision.multiplier, std::memory_order_relaxed);
}

FrameGenerationDecision GetFrameGenerationDecision() {
    return {published_state.load(std::memory_order_relaxed),
            published_multiplier.load(std::memory_order_relaxed)};
}

std::string GetLsfgShaderDllPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "lsfg/Lossless.dll";
}

bool IsLsfgShaderDllPresent() {
    return FileUtil::Exists(GetLsfgShaderDllPath());
}

Layout::FramebufferLayout ScaleLayoutToNative(const Layout::FramebufferLayout& layout,
                                              u32 resolution_scale) {
    const u32 native_top = layout.is_rotated ? Core::kScreenTopWidth : Core::kScreenTopHeight;
    const u32 native_bottom =
        layout.is_rotated ? Core::kScreenBottomWidth : Core::kScreenBottomHeight;

    const auto needed = [resolution_scale](const Common::Rectangle<u32>& rect, u32 native) {
        const u32 width = rect.GetWidth();
        return width == 0
                   ? 0.0f
                   : static_cast<float>(native * resolution_scale) / static_cast<float>(width);
    };

    float scale = 0.0f;
    if (layout.top_screen_enabled) {
        scale = std::max(scale, needed(layout.top_screen, native_top));
    }
    if (layout.bottom_screen_enabled) {
        scale = std::max(scale, needed(layout.bottom_screen, native_bottom));
    }
    if (layout.additional_screen_enabled) {
        scale = std::max(scale,
                         needed(layout.additional_screen,
                                layout.additional_screen_is_bottom ? native_bottom : native_top));
    }

    if (!(scale > 0.0f) || scale >= 1.0f) {
        return layout;
    }

    const u32 width = std::max(1u, static_cast<u32>(std::lround(layout.width * scale)));
    const u32 height = std::max(1u, static_cast<u32>(std::lround(layout.height * scale)));

    const auto coord = [&](u32 value, u32 from, u32 to) {
        return value >= from ? to : static_cast<u32>(std::lround(value * scale));
    };
    const auto scale_rect = [&](const Common::Rectangle<u32>& rect) {
        return Common::Rectangle<u32>{
            coord(rect.left, layout.width, width),
            coord(rect.top, layout.height, height),
            coord(rect.right, layout.width, width),
            coord(rect.bottom, layout.height, height),
        };
    };

    Layout::FramebufferLayout reduced = layout;
    reduced.width = width;
    reduced.height = height;
    reduced.top_screen = scale_rect(layout.top_screen);
    reduced.bottom_screen = scale_rect(layout.bottom_screen);
    reduced.additional_screen = scale_rect(layout.additional_screen);
    reduced.cardboard.top_screen_right_eye =
        static_cast<u32>(std::lround(layout.cardboard.top_screen_right_eye * scale));
    reduced.cardboard.bottom_screen_right_eye =
        static_cast<u32>(std::lround(layout.cardboard.bottom_screen_right_eye * scale));
    reduced.cardboard.user_x_shift =
        static_cast<s32>(std::lround(layout.cardboard.user_x_shift * scale));
    return reduced;
}

} // namespace VideoCore
