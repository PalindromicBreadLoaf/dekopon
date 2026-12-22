// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>

namespace SwitchFrontend {

struct ModuleCheck {
    std::string error;
    bool can_run_games{true};
};

ModuleCheck CheckRuntimeModules();

} // namespace SwitchFrontend
