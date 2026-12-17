// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>

#include "citra_switch/banner/banner_loader.h"
#include "core/loader/loader.h"

namespace SwitchFrontend::Banner {

namespace {

// So some games just don't render their banner right and the 3DS just takes it?
// I would really love to know why the 3DS renderer is okay with this because
// it shouldn't be to my knowledge.
void Correct(u64 program_id, std::vector<Scene>& scenes) {
    Matrix correction;
    switch (program_id) {
    case 0x000400000015D800: // IRONFALL Invasion: a plane sized in screen pixels.
        correction.m[0] = correction.m[5] = correction.m[10] = 20.0f / 219.4f;
        break;
    case 0x0004000000125400: // Toy Stunt Bike: a box whose window faces sideways.
        correction.m = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0};
        break;
    case 0x0004000000077C00: // Petz Beach: authored a fraction of the usual size.
        correction.m = {16, 0, 0, 0, 0, 16, 0, -4.5f, 0, 0, 16, 0};
        break;
    default:
        return;
    }
    for (Scene& scene : scenes) {
        scene.correction = correction;
    }
}

} // namespace

LoadedBanner LoadTitleBanner(const std::string& path, Language language) {
    LoadedBanner out;
    const std::unique_ptr<Loader::AppLoader> loader = Loader::GetLoader(path);
    std::vector<u8> data;
    if (!loader || loader->ReadBanner(data) != Loader::ResultStatus::Success) {
        return out;
    }
    out.scenes = LoadScenes(data, language);
    u64 program_id = 0;
    if (loader->ReadProgramId(program_id) == Loader::ResultStatus::Success) {
        Correct(program_id, out.scenes);
    }
    if (!LoadSound(data, out.sound)) {
        out.sound = {};
    }
    return out;
}

} // namespace SwitchFrontend::Banner
