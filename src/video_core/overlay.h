// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <vector>

#include "common/common_types.h"

// A render-agnostic description of an on-screen overlay menu. The frontend fills it in from the
// input thread and the active renderer reads it back on the emulation thread to draw it on top of
// the game.
namespace VideoCore {

struct OverlayMenuItem {
    std::string label;
    std::string value;
    bool is_action{};
    bool is_header{};
};

// Half the side of a drag handle as a fraction of the canvas' short edge.
constexpr float OverlayEditorHandleHalf = 0.026f;

struct OverlayEditorBox {
    float x{};
    float y{};
    float w{};
    float h{};
    bool selected{};
    bool top_screen{};
    std::string label;
};

struct OverlayEditorButton {
    float x{};
    float y{};
    float w{};
    float h{};
    bool active{};
    std::string label;
};

struct OverlayEditorGuide {
    bool vertical{};
    float position{};
};

struct OverlayEditorView {
    bool active{};
    u32 rotation{}; // Clockwise degrees from canvas to panel.
    std::vector<OverlayEditorBox> boxes; // Back to front.
    std::vector<OverlayEditorButton> buttons;
    std::vector<OverlayEditorGuide> guides;
    std::string readout;
    std::string hint;
};

struct OverlayMenuState {
    bool visible{};
    std::string title;
    std::vector<OverlayMenuItem> items;
    int selected{};
    std::string hint; // Footer help text.
    int rotation_override{-1};
    OverlayEditorView editor;
};

// Clockwise rotation the renderer applies to everything it draws over the game.
void SetOverlayRotation(u32 degrees);
u32 GetOverlayRotation();

// Publishes the latest overlay description (called from the input thread).
void SetOverlayMenuState(const OverlayMenuState& state);

// Snapshots the current overlay description (called from the renderer/emulation thread).
OverlayMenuState GetOverlayMenuState();

// Skip the copy above when nothing is shown.
bool IsOverlayMenuVisible();

// Shader-compilation activity.
void NotifyShaderCompileBegin();
void NotifyShaderCompileEnd();
u32 GetPendingShaderCompiles();

// A short-lived message shown over the game, used to report things the player asked for.
// Posting a new one replaces whatever is showing.
void PostOverlayToast(const std::string& text, u32 duration_ms = 2500);

// Returns the live toast text, or an empty string once it has expired.
std::string GetOverlayToast();

} // namespace VideoCore
