// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <functional>
#include <string>

namespace brls {
class Activity;
}

namespace SwitchFrontend::Shell {

using PathChosenFn = std::function<void(const std::string& path)>;

brls::Activity* CreateFilePickerActivity(const std::string& title, const std::string& directory,
                                         PathChosenFn on_chosen);

brls::Activity* CreateFolderPickerActivity(const std::string& title, const std::string& directory,
                                           PathChosenFn on_chosen);

} // namespace SwitchFrontend::Shell
