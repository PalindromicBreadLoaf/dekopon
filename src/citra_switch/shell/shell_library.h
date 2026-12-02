// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>

namespace brls {
class View;
}

namespace SwitchFrontend::Shell {

namespace Library {
void Start();
void Rescan();
void Pump();
void Stop();
} // namespace Library

// The launcher's root view.
brls::View* CreateLibraryView(std::function<void()> open_menu);

// Rescan and cover-cache actions
brls::View* CreateLibraryToolsPage();

} // namespace SwitchFrontend::Shell
