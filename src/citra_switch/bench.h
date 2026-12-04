// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string>

// Fun little benchmark things so profiling is consistent :>
namespace SwitchFrontend::Bench {

std::optional<std::string> TakePending();

bool PendingExists();

void OnGameStarted();

void OnGameStopped();

bool Tick();

} // namespace SwitchFrontend::Bench
