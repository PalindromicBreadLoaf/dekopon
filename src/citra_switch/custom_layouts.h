// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>

namespace SwitchFrontend {

inline constexpr int kNumCustomLayouts = 4;

enum class LayoutOrientation : std::uint8_t {
    Landscape,
    Portrait,
    PortraitFlipped,
};

struct LayoutRect {
    float x{};
    float y{};
    float w{};
    float h{};

    float Right() const {
        return x + w;
    }
    float Bottom() const {
        return y + h;
    }
};

struct CustomLayout {
    std::string name;
    LayoutOrientation orientation{LayoutOrientation::Landscape};
    LayoutRect top;
    LayoutRect bottom;
    int top_opacity{100};
    int bottom_opacity{100};
    bool top_on_top{}; // Which screen is drawn last.
};

enum class LayoutPreset {
    Stack,
    SideBySide,
    LargeTop,
    LargeBottom,
    BottomOverlay,
    Count,
};

inline constexpr int kNumLayoutPresets = static_cast<int>(LayoutPreset::Count);

const char* LayoutPresetName(LayoutPreset preset);
const char* LayoutOrientationName(LayoutOrientation orientation);

struct CanvasSize {
    float width;
    float height;
};
CanvasSize ReferenceCanvas(LayoutOrientation orientation);

void ApplyPresetTo(CustomLayout& layout, LayoutPreset preset);

void LoadCustomLayouts();

CustomLayout GetCustomLayout(int slot);
void SetCustomLayout(int slot, const CustomLayout& layout);
void SaveCustomLayouts();

std::string CustomLayoutName(int slot);

int GetActiveCustomLayout();
void SetActiveCustomLayout(int slot);

void ApplyActiveCustomLayout(std::uint32_t output_width, std::uint32_t output_height);

void ToggleCustomLayoutSwap();

} // namespace SwitchFrontend
