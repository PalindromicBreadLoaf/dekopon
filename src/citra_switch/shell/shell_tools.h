// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace brls {
class View;
}

namespace SwitchFrontend::Shell {

brls::View* CreateInstallPage();
brls::View* CreateArticPage();
brls::View* CreatePathsPage();

} // namespace SwitchFrontend::Shell
