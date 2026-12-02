// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// Statistical sampling profiler for Switch.
#include <string>

namespace SwitchFrontend {

constexpr float kProfileCaptureSeconds = 30.0f;

bool IsProfileCaptureRunning();

void StartProfileCapture(float seconds, const std::string& description,
                         const std::string& report_dir);

void StopProfileCapture();

void ShutdownProfileCapture();

} // namespace SwitchFrontend
