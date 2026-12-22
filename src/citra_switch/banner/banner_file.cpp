// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstring>
#include <string_view>

#include "citra_switch/banner/banner_file.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr std::size_t HeaderSize = 0x88;
constexpr std::size_t MaxSceneSize = 0x800000;
constexpr std::uint32_t MaxSoundFrames = 48000 * 30;

struct Bytes {
    std::span<const std::uint8_t> data;

    std::uint32_t U8(std::size_t offset) const {
        return offset < data.size() ? data[offset] : 0;
    }
    std::uint32_t U16(std::size_t offset) const {
        return U8(offset) | U8(offset + 1) << 8;
    }
    std::uint32_t U32(std::size_t offset) const {
        return U16(offset) | U16(offset + 2) << 16;
    }
    bool Magic(std::size_t offset, const char* magic) const {
        return offset + 4 <= data.size() && std::memcmp(data.data() + offset, magic, 4) == 0;
    }
};

std::vector<std::uint8_t> DecompressLz11(std::span<const std::uint8_t> input) {
    const Bytes in{input};
    if (in.U8(0) != 0x11) {
        return {};
    }
    std::size_t size = in.U32(0) >> 8;
    std::size_t pos = 4;
    if (size == 0) {
        size = in.U32(4);
        pos = 8;
    }
    if (size > MaxSceneSize) {
        return {};
    }

    std::vector<std::uint8_t> out;
    out.reserve(size);
    while (out.size() < size && pos < input.size()) {
        const std::uint32_t flags = in.U8(pos++);
        for (int bit = 0; bit < 8 && out.size() < size; ++bit) {
            if (!(flags & (0x80 >> bit))) {
                out.push_back(static_cast<std::uint8_t>(in.U8(pos++)));
                continue;
            }
            const std::uint32_t first = in.U8(pos);
            std::size_t length;
            if (first >> 4 == 0) {
                length = ((first & 0xF) << 4 | in.U8(pos + 1) >> 4) + 0x11;
                pos += 1;
            } else if (first >> 4 == 1) {
                length = ((first & 0xF) << 12 | in.U8(pos + 1) << 4 | in.U8(pos + 2) >> 4) + 0x111;
                pos += 2;
            } else {
                length = (first >> 4) + 1;
            }
            const std::size_t distance = ((in.U8(pos) & 0xF) << 8 | in.U8(pos + 1)) + 1;
            pos += 2;
            if (distance > out.size()) {
                return {};
            }
            length = std::min(length, size - out.size());
            for (std::size_t i = 0; i < length; ++i) {
                out.push_back(out[out.size() - distance]);
            }
        }
    }
    if (out.size() != size) {
        return {};
    }
    return out;
}

void DecodeDspAdpcm(const Bytes& in, std::size_t data, const std::array<std::int16_t, 16>& coefs,
                    int history1, int history2, std::uint32_t frames, std::int16_t* out) {
    std::uint32_t done = 0;
    for (std::size_t block = data; done < frames; block += 8) {
        const std::uint32_t header = in.U8(block);
        const int scale = 1 << (header & 0xF);
        const std::uint32_t predictor = std::min<std::uint32_t>(header >> 4, 7);
        for (int i = 0; i < 14 && done < frames; ++i, ++done) {
            const std::uint32_t byte = in.U8(block + 1 + i / 2);
            int nibble = i % 2 == 0 ? byte >> 4 : byte & 0xF;
            if (nibble >= 8) {
                nibble -= 16;
            }
            const int sample =
                std::clamp(((nibble * scale) * 2048 + 1024 + coefs[predictor * 2] * history1 +
                            coefs[predictor * 2 + 1] * history2) >>
                               11,
                           -32768, 32767);
            history2 = history1;
            history1 = sample;
            out[done * 2] = static_cast<std::int16_t>(sample);
        }
    }
}

Language OtherRegion(Language language) {
    switch (language) {
    case Language::EurEnglish:
        return Language::UsaEnglish;
    case Language::EurFrench:
        return Language::UsaFrench;
    case Language::EurSpanish:
        return Language::UsaSpanish;
    case Language::EurPortuguese:
        return Language::UsaPortuguese;
    case Language::UsaEnglish:
        return Language::EurEnglish;
    case Language::UsaFrench:
        return Language::EurFrench;
    case Language::UsaSpanish:
        return Language::EurSpanish;
    case Language::UsaPortuguese:
        return Language::EurPortuguese;
    default:
        return language;
    }
}

} // namespace

Language ChooseLanguage(int region, int system_language, char product_region) {
    if (region < 0) {
        region = product_region == 'J' ? 0 : product_region == 'P' ? 2 : 1;
    }
    if (region == 0) {
        return Language::Japanese;
    }
    const bool usa = region == 1;
    switch (system_language) {
    case 2:
        return usa ? Language::UsaFrench : Language::EurFrench;
    case 3:
        return Language::EurGerman;
    case 4:
        return Language::EurItalian;
    case 5:
        return usa ? Language::UsaSpanish : Language::EurSpanish;
    case 8:
        return Language::EurDutch;
    case 9:
        return usa ? Language::UsaPortuguese : Language::EurPortuguese;
    case 10:
        return Language::EurRussian;
    default:
        return usa ? Language::UsaEnglish : Language::EurEnglish;
    }
}

namespace {

void ReplaceTextures(Scene& scene, const std::vector<Texture>& replacements) {
    for (Texture& texture : scene.textures) {
        const auto replacement =
            std::ranges::find(replacements, std::string_view{texture.name}, &Texture::name);
        if (!texture.name.empty() && replacement != replacements.end()) {
            texture = *replacement;
        }
    }
}

} // namespace

std::vector<Scene> LoadScenes(std::span<const std::uint8_t> banner, Language language) {
    const Bytes in{banner};
    if (banner.size() < HeaderSize || !in.Magic(0, "CBMD")) {
        return {};
    }
    const auto load = [&](Language slot) {
        const std::size_t offset = in.U32(8 + 4 * static_cast<std::size_t>(slot));
        if (offset == 0 || offset >= banner.size()) {
            return std::vector<std::uint8_t>{};
        }
        return DecompressLz11(banner.subspan(offset));
    };

    std::vector<Scene> scenes(1);
    const bool has_common = ParseCgfx(load(Language::Common), scenes[0]);
    std::vector<std::uint8_t> localised = load(language);
    if (localised.empty()) {
        localised = load(OtherRegion(language));
    }
    if (!has_common) {
        scenes.clear();
        for (int slot = static_cast<int>(Language::UsaEnglish);
             localised.empty() && slot <= static_cast<int>(Language::UsaPortuguese); ++slot) {
            localised = load(static_cast<Language>(slot));
        }
        for (int slot = static_cast<int>(Language::EurEnglish);
             localised.empty() && slot <= static_cast<int>(Language::Japanese); ++slot) {
            localised = load(static_cast<Language>(slot));
        }
    }
    if (localised.empty()) {
        return scenes;
    }

    Scene scene;
    if (ParseCgfx(localised, scene)) {
        if (has_common && scene.light_sets.empty()) {
            scene.lights = scenes[0].lights;
            scene.light_sets = scenes[0].light_sets;
        }
        if (has_common) {
            ReplaceTextures(scenes[0], scene.textures);
        }
        scenes.push_back(std::move(scene));
    } else if (has_common) {
        ReplaceTextures(scenes[0], ParseCgfxTextures(localised));
    }
    return scenes;
}

bool LoadSound(std::span<const std::uint8_t> banner, Sound& sound) {
    const Bytes file{banner};
    if (banner.size() < HeaderSize || !file.Magic(0, "CBMD")) {
        return false;
    }
    const std::size_t start = file.U32(0x84);
    if (start == 0 || start >= banner.size()) {
        return false;
    }
    const Bytes in{banner.subspan(start)};
    if (!in.Magic(0, "CWAV")) {
        return false;
    }
    const std::size_t info = in.U32(0x18);
    const std::size_t data = in.U32(0x24);
    if (!in.Magic(info, "INFO") || !in.Magic(data, "DATA")) {
        return false;
    }

    const std::uint32_t encoding = in.U8(info + 8);
    const std::uint32_t frames = in.U32(info + 0x14);
    const std::size_t table = info + 0x1C;
    const std::uint32_t channels = in.U32(table);
    if (frames == 0 || frames > MaxSoundFrames || channels == 0 || channels > 2 || encoding > 2) {
        return false;
    }

    sound.sample_rate = in.U32(info + 0xC);
    sound.samples.assign(std::size_t{frames} * 2, 0);
    for (std::uint32_t channel = 0; channel < channels; ++channel) {
        const std::size_t entry = table + in.U32(table + 4 + channel * 8 + 4);
        const std::size_t samples = data + 8 + in.U32(entry + 4);
        std::int16_t* const out = sound.samples.data() + channel;
        if (encoding == 2) {
            const std::size_t adpcm = entry + in.U32(entry + 12);
            std::array<std::int16_t, 16> coefs;
            for (std::size_t i = 0; i < coefs.size(); ++i) {
                coefs[i] = static_cast<std::int16_t>(in.U16(adpcm + i * 2));
            }
            DecodeDspAdpcm(in, samples, coefs, static_cast<std::int16_t>(in.U16(adpcm + 0x22)),
                           static_cast<std::int16_t>(in.U16(adpcm + 0x24)), frames, out);
        } else if (encoding == 1) {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i * 2] = static_cast<std::int16_t>(in.U16(samples + i * 2));
            }
        } else {
            for (std::uint32_t i = 0; i < frames; ++i) {
                out[i * 2] = static_cast<std::int16_t>(in.U8(samples + i) << 8);
            }
        }
    }
    if (channels == 1) {
        for (std::uint32_t i = 0; i < frames; ++i) {
            sound.samples[i * 2 + 1] = sound.samples[i * 2];
        }
    }
    return sound.sample_rate != 0;
}

} // namespace SwitchFrontend::Banner
