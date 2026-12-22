// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include "citra_switch/banner/banner_loader.h"
#include "core/loader/loader.h"

namespace SwitchFrontend::Banner {

LoadedBanner LoadTitleBanner(const std::string& path, Language language) {
    LoadedBanner out;
    const std::unique_ptr<Loader::AppLoader> loader = Loader::GetLoader(path);
    std::vector<u8> data;
    if (!loader || loader->ReadBanner(data) != Loader::ResultStatus::Success) {
        return out;
    }
    out.scenes = LoadScenes(data, language);
    if (!LoadSound(data, out.sound)) {
        out.sound = {};
    }
    return out;
}

} // namespace SwitchFrontend::Banner
