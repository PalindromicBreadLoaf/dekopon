// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include "common/common_types.h"
#include "core/frontend/framebuffer_layout.h"

namespace VideoCore {

enum class FrameGenerationState {
    Off,
    Waiting,     // Not enough guest frames yet to classify the title.
    Bypassed,    // The title draws too often to interpolate without slowing it down.
    Active,      // Interpolating.
    Unavailable, // The interpolation chain could not be opened.
    Preparing,   // The chain's shaders are being built from Lossless.dll.
};

struct FrameGenerationDecision {
    FrameGenerationState state{FrameGenerationState::Off};
    u32 multiplier{};
};

const char* FrameGenerationStateName(FrameGenerationState state);

void CountGuestFrame();
void CountGuestVBlank();

void SetDisplayRefreshHz(double hz);

FrameGenerationDecision UpdateFrameGenerationGate();

void PublishFrameGenerationDecision(const FrameGenerationDecision& decision);
FrameGenerationDecision GetFrameGenerationDecision();

std::string GetLsfgShaderDllPath();
bool IsLsfgShaderDllPresent();

Layout::FramebufferLayout ScaleLayoutToNative(const Layout::FramebufferLayout& layout,
                                              u32 resolution_scale);

} // namespace VideoCore
