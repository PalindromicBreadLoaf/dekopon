// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace SwitchFrontend {

namespace EditorButton {
inline constexpr std::uint32_t Up = 1u << 0;
inline constexpr std::uint32_t Down = 1u << 1;
inline constexpr std::uint32_t Left = 1u << 2;
inline constexpr std::uint32_t Right = 1u << 3;
inline constexpr std::uint32_t A = 1u << 4;
inline constexpr std::uint32_t B = 1u << 5;
inline constexpr std::uint32_t X = 1u << 6;
inline constexpr std::uint32_t Y = 1u << 7;
inline constexpr std::uint32_t L = 1u << 8;
inline constexpr std::uint32_t R = 1u << 9;
inline constexpr std::uint32_t ZL = 1u << 10;
inline constexpr std::uint32_t ZR = 1u << 11;
inline constexpr std::uint32_t Plus = 1u << 12;
} // namespace EditorButton

struct LayoutEditorInput {
    bool touching{};
    float touch_x{}; // Fractions of the physical panel.
    float touch_y{};
    std::uint32_t held{};    // EditorButton bits.
    std::uint32_t pressed{}; // Buttons that went down this frame.
};

bool IsLayoutEditorActive();

void OpenLayoutEditor();

void UpdateLayoutEditor(const LayoutEditorInput& input);

void CloseLayoutEditor(bool save);

} // namespace SwitchFrontend
