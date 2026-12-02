// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string>

// The borealis launcher. Does not run while games are running.
namespace SwitchFrontend {

std::optional<std::string> RunShell();

void SetShellNotice(const std::string& text);

namespace Shell {

void RequestLaunch(const std::string& path);

} // namespace Shell

} // namespace SwitchFrontend
