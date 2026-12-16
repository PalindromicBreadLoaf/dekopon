// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <sstream>

#include <fmt/format.h>
#include <INIReader.h>

#include "citra_switch/custom_layouts.h"
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/settings.h"

namespace SwitchFrontend {

namespace {

constexpr float kTopWidth = 400.0f;
constexpr float kBottomWidth = 320.0f;
constexpr float kScreenHeight = 240.0f;

std::mutex s_mutex;
std::array<CustomLayout, kNumCustomLayouts> s_layouts;
int s_active = -1;
bool s_swapped = false;
bool s_loaded = false;

std::string DefaultName(int slot) {
    return fmt::format("Custom {}", slot + 1);
}

LayoutRect Normalize(float x, float y, float w, float h, CanvasSize canvas) {
    return {x / canvas.width, y / canvas.height, w / canvas.width, h / canvas.height};
}

void EnsureLoadedLocked() {
    if (s_loaded) {
        return;
    }
    s_loaded = true;
    for (int i = 0; i < kNumCustomLayouts; ++i) {
        s_layouts[i].name = DefaultName(i);
        ApplyPresetTo(s_layouts[i], LayoutPreset::Stack);
    }
}

std::string ConfigPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::ConfigDir) + "custom_layouts.ini";
}

std::string SanitizeName(std::string name) {
    std::replace_if(
        name.begin(), name.end(), [](char c) { return c == '\n' || c == '\r' || c == '='; }, ' ');
    if (name.size() > 24) {
        name.resize(24);
    }
    return name;
}

float Clamp01(double v, float fallback) {
    return std::isfinite(v) ? static_cast<float>(std::clamp(v, -2.0, 4.0)) : fallback;
}

LayoutRect ReadRect(const INIReader& ini, const std::string& section, const std::string& key,
                    const LayoutRect& fallback) {
    return {Clamp01(ini.GetReal(section, key + "_x", fallback.x), fallback.x),
            Clamp01(ini.GetReal(section, key + "_y", fallback.y), fallback.y),
            Clamp01(ini.GetReal(section, key + "_w", fallback.w), fallback.w),
            Clamp01(ini.GetReal(section, key + "_h", fallback.h), fallback.h)};
}

void WriteRect(std::ostringstream& out, const std::string& key, const LayoutRect& rect) {
    out << key << "_x = " << rect.x << '\n'
        << key << "_y = " << rect.y << '\n'
        << key << "_w = " << rect.w << '\n'
        << key << "_h = " << rect.h << '\n';
}

} // namespace

const char* LayoutPresetName(LayoutPreset preset) {
    switch (preset) {
    case LayoutPreset::Stack:
        return "Stacked";
    case LayoutPreset::SideBySide:
        return "Side by side";
    case LayoutPreset::LargeTop:
        return "Large top, small bottom";
    case LayoutPreset::LargeBottom:
        return "Large bottom, small top";
    case LayoutPreset::BottomOverlay:
        return "Bottom over top";
    case LayoutPreset::Count:
        break;
    }
    return "";
}

const char* LayoutOrientationName(LayoutOrientation orientation) {
    switch (orientation) {
    case LayoutOrientation::Landscape:
        return "Landscape";
    case LayoutOrientation::Portrait:
        return "Portrait";
    case LayoutOrientation::PortraitFlipped:
        return "Portrait (flipped)";
    }
    return "";
}

CanvasSize ReferenceCanvas(LayoutOrientation orientation) {
    return orientation == LayoutOrientation::Landscape ? CanvasSize{1280.0f, 720.0f}
                                                       : CanvasSize{720.0f, 1280.0f};
}

void ApplyPresetTo(CustomLayout& layout, LayoutPreset preset) {
    const CanvasSize canvas = ReferenceCanvas(layout.orientation);
    const float cw = canvas.width;
    const float ch = canvas.height;
    const bool wide = cw >= ch;

    const auto large_and_small = [&](bool large_top) {
        const float large_w = large_top ? kTopWidth : kBottomWidth;
        const float small_w = large_top ? kBottomWidth : kTopWidth;
        float large_scale;
        float small_scale;
        float lx;
        float ly;
        float sx;
        float sy;
        if (wide) {
            large_scale = std::min(cw * 0.78f / large_w, ch / kScreenHeight);
            const float lw = large_w * large_scale;
            const float lh = kScreenHeight * large_scale;
            lx = 0.0f;
            ly = (ch - lh) / 2.0f;
            small_scale = std::min((cw - lw) / small_w, large_scale);
            sx = lw + (cw - lw - small_w * small_scale) / 2.0f;
            sy = ly + lh - kScreenHeight * small_scale;
        } else {
            large_scale = cw / large_w;
            small_scale = large_scale * 0.6f;
            const float lh = kScreenHeight * large_scale;
            const float sh = kScreenHeight * small_scale;
            ly = (ch - lh - sh) / 2.0f;
            lx = 0.0f;
            sx = (cw - small_w * small_scale) / 2.0f;
            sy = ly + lh;
        }
        const LayoutRect large =
            Normalize(lx, ly, large_w * large_scale, kScreenHeight * large_scale, canvas);
        const LayoutRect small =
            Normalize(sx, sy, small_w * small_scale, kScreenHeight * small_scale, canvas);
        layout.top = large_top ? large : small;
        layout.bottom = large_top ? small : large;
    };

    switch (preset) {
    case LayoutPreset::Stack: {
        const float s = std::min(cw / kTopWidth, ch / (kScreenHeight * 2.0f));
        const float top_y = (ch - kScreenHeight * 2.0f * s) / 2.0f;
        layout.top = Normalize((cw - kTopWidth * s) / 2.0f, top_y, kTopWidth * s,
                               kScreenHeight * s, canvas);
        layout.bottom = Normalize((cw - kBottomWidth * s) / 2.0f, top_y + kScreenHeight * s,
                                  kBottomWidth * s, kScreenHeight * s, canvas);
        break;
    }
    case LayoutPreset::SideBySide: {
        const float s = std::min(cw / (kTopWidth + kBottomWidth), ch / kScreenHeight);
        const float x0 = (cw - (kTopWidth + kBottomWidth) * s) / 2.0f;
        const float y0 = (ch - kScreenHeight * s) / 2.0f;
        layout.top = Normalize(x0, y0, kTopWidth * s, kScreenHeight * s, canvas);
        layout.bottom = Normalize(x0 + kTopWidth * s, y0, kBottomWidth * s, kScreenHeight * s,
                                  canvas);
        break;
    }
    case LayoutPreset::LargeTop:
        large_and_small(true);
        break;
    case LayoutPreset::LargeBottom:
        large_and_small(false);
        break;
    case LayoutPreset::BottomOverlay: {
        const float s = std::min(cw / kTopWidth, ch / kScreenHeight);
        const float tw = kTopWidth * s;
        const float th = kScreenHeight * s;
        const float bs = cw * 0.38f / kBottomWidth;
        const float bw = kBottomWidth * bs;
        const float bh = kScreenHeight * bs;
        const float ty = (ch - th) / 2.0f;
        layout.top = Normalize((cw - tw) / 2.0f, ty, tw, th, canvas);
        layout.bottom = Normalize(cw - bw, std::min(ch - bh, ty + th - bh), bw, bh, canvas);
        layout.top_on_top = false;
        break;
    }
    case LayoutPreset::Count:
        break;
    }
}

void LoadCustomLayouts() {
    std::lock_guard lock{s_mutex};
    s_loaded = false;
    EnsureLoadedLocked();

    std::string buffer;
    FileUtil::ReadFileToString(true, ConfigPath(), buffer);
    if (buffer.empty()) {
        return;
    }
    INIReader ini{buffer.c_str(), buffer.size()};
    if (ini.ParseError() < 0) {
        LOG_WARNING(Config, "Failed to parse {}", ConfigPath());
        return;
    }

    for (int i = 0; i < kNumCustomLayouts; ++i) {
        const std::string section = fmt::format("Layout{}", i + 1);
        CustomLayout& layout = s_layouts[i];
        const std::string name = SanitizeName(ini.Get(section, "name", ""));
        if (!name.empty()) {
            layout.name = name;
        }
        layout.orientation = static_cast<LayoutOrientation>(
            std::clamp<long>(ini.GetInteger(section, "orientation", 0), 0, 2));
        layout.top = ReadRect(ini, section, "top", layout.top);
        layout.bottom = ReadRect(ini, section, "bottom", layout.bottom);
        layout.top_opacity =
            static_cast<int>(std::clamp<long>(ini.GetInteger(section, "top_opacity", 100), 10, 100));
        layout.bottom_opacity = static_cast<int>(
            std::clamp<long>(ini.GetInteger(section, "bottom_opacity", 100), 10, 100));
        layout.top_on_top = ini.GetBoolean(section, "top_on_top", false);
    }
}

CustomLayout GetCustomLayout(int slot) {
    std::lock_guard lock{s_mutex};
    EnsureLoadedLocked();
    return s_layouts[std::clamp(slot, 0, kNumCustomLayouts - 1)];
}

void SetCustomLayout(int slot, const CustomLayout& layout) {
    if (slot < 0 || slot >= kNumCustomLayouts) {
        return;
    }
    std::lock_guard lock{s_mutex};
    EnsureLoadedLocked();
    s_layouts[slot] = layout;
    s_layouts[slot].name = SanitizeName(layout.name);
    if (s_layouts[slot].name.empty()) {
        s_layouts[slot].name = DefaultName(slot);
    }
}

void SaveCustomLayouts() {
    std::ostringstream out;
    {
        std::lock_guard lock{s_mutex};
        EnsureLoadedLocked();
        out << "# Screen layouts made in the layout editor.\n";
        for (int i = 0; i < kNumCustomLayouts; ++i) {
            const CustomLayout& layout = s_layouts[i];
            out << "\n[Layout" << (i + 1) << "]\n"
                << "name = " << layout.name << '\n'
                << "orientation = " << static_cast<int>(layout.orientation) << '\n';
            WriteRect(out, "top", layout.top);
            WriteRect(out, "bottom", layout.bottom);
            out << "top_opacity = " << layout.top_opacity << '\n'
                << "bottom_opacity = " << layout.bottom_opacity << '\n'
                << "top_on_top = " << (layout.top_on_top ? "true" : "false") << '\n';
        }
    }
    const std::string path = ConfigPath();
    FileUtil::CreateFullPath(path);
    FileUtil::WriteStringToFile(true, path, out.str());
}

std::string CustomLayoutName(int slot) {
    return GetCustomLayout(slot).name;
}

int GetActiveCustomLayout() {
    std::lock_guard lock{s_mutex};
    return s_active;
}

void SetActiveCustomLayout(int slot) {
    std::lock_guard lock{s_mutex};
    if (s_active != slot) {
        s_swapped = false;
    }
    s_active = slot;
}

void ToggleCustomLayoutSwap() {
    std::lock_guard lock{s_mutex};
    s_swapped = !s_swapped;
}

void ApplyActiveCustomLayout(std::uint32_t output_width, std::uint32_t output_height) {
    CustomLayout layout;
    bool swapped;
    {
        std::lock_guard lock{s_mutex};
        if (s_active < 0) {
            return;
        }
        EnsureLoadedLocked();
        layout = s_layouts[s_active];
        swapped = s_swapped;
    }

    const bool portrait = layout.orientation != LayoutOrientation::Landscape;
    const float cw = static_cast<float>(portrait ? output_height : output_width);
    const float ch = static_cast<float>(portrait ? output_width : output_height);

    LayoutRect top = swapped ? layout.bottom : layout.top;
    LayoutRect bottom = swapped ? layout.top : layout.bottom;
    if (layout.top_on_top) {
        std::swap(top, bottom);
    }

    auto& v = Settings::values;
    const auto px = [](float fraction, float extent) {
        return static_cast<u16>(std::clamp(std::lround(fraction * extent), 0L, 65535L));
    };
    const auto size_px = [](float fraction, float extent) {
        return static_cast<u16>(std::clamp(std::lround(fraction * extent), 1L, 65535L));
    };
    v.custom_top_x = px(top.x, cw);
    v.custom_top_y = px(top.y, ch);
    v.custom_top_width = size_px(top.w, cw);
    v.custom_top_height = size_px(top.h, ch);
    v.custom_bottom_x = px(bottom.x, cw);
    v.custom_bottom_y = px(bottom.y, ch);
    v.custom_bottom_width = size_px(bottom.w, cw);
    v.custom_bottom_height = size_px(bottom.h, ch);
    v.custom_second_layer_opacity = 100;
    v.custom_top_opacity = static_cast<u16>(layout.top_opacity);
    v.custom_bottom_opacity = static_cast<u16>(layout.bottom_opacity);
    v.swap_screen = layout.top_on_top;
    v.upright_screen = portrait;
    v.upright_screen_flipped = layout.orientation == LayoutOrientation::PortraitFlipped;
    v.layout_option = Settings::LayoutOption::CustomLayout;
}

} // namespace SwitchFrontend
