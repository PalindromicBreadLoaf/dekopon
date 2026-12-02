// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "citra_switch/menu_data.h"
#include "citra_switch/settings_registry.h"

namespace brls {
class View;
}

namespace SwitchFrontend::Shell {

brls::View* CreateSettingsPage(Category category);

void OpenPerGameSettings(const GameEntry& game);

// This only batches the config.ini write.
void CommitSettingsIfDirty();

} // namespace SwitchFrontend::Shell
