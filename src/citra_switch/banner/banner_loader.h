// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <string>
#include <vector>

#include "citra_switch/banner/banner_file.h"

namespace SwitchFrontend::Banner {

struct LoadedBanner {
    std::vector<Scene> scenes;
    Sound sound;
};

LoadedBanner LoadTitleBanner(const std::string& path, Language language);

} // namespace SwitchFrontend::Banner
