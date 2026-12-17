// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "citra_switch/banner/banner_scene.h"

namespace SwitchFrontend::Banner {

/// Language slots of a CBMD header.
enum class Language {
    Common = 0,
    EurEnglish,
    EurFrench,
    EurGerman,
    EurItalian,
    EurSpanish,
    EurDutch,
    EurPortuguese,
    EurRussian,
    Japanese,
    UsaEnglish,
    UsaFrench,
    UsaSpanish,
    UsaPortuguese,
};

struct Sound {
    std::uint32_t sample_rate{};
    std::vector<std::int16_t> samples;
};

Language ChooseLanguage(int region, int system_language, char product_region);

std::vector<Scene> LoadScenes(std::span<const std::uint8_t> banner, Language language);
bool LoadSound(std::span<const std::uint8_t> banner, Sound& sound);

bool ParseCgfx(std::span<const std::uint8_t> cgfx, Scene& scene);
std::vector<Texture> ParseCgfxTextures(std::span<const std::uint8_t> cgfx);

} // namespace SwitchFrontend::Banner
