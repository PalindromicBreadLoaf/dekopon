// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <mutex>

#include "audio_core/horizon_audio_out.h"
#include "citra_switch/banner/banner_audio.h"

namespace SwitchFrontend::Banner {

struct Player::Impl {
    std::mutex mutex;
    std::shared_ptr<const Sound> sound;
    double position{};
    double step{};
    AudioCore::Horizon::AudioOut* output{};
    std::uint32_t output_rate{};

    static void Fill(void* user_data, std::int16_t* out, std::size_t frames) {
        auto& self = *static_cast<Impl*>(user_data);
        std::scoped_lock lock{self.mutex};
        std::fill_n(out, frames * 2, std::int16_t{0});
        if (!self.sound) {
            return;
        }
        const std::vector<std::int16_t>& samples = self.sound->samples;
        const std::size_t length = samples.size() / 2;
        for (std::size_t i = 0; i < frames; ++i, self.position += self.step) {
            const auto index = static_cast<std::size_t>(self.position);
            if (index + 1 >= length) {
                return;
            }
            const double mix = self.position - static_cast<double>(index);
            for (int channel = 0; channel < 2; ++channel) {
                const double a = samples[index * 2 + channel];
                const double b = samples[index * 2 + 2 + channel];
                out[i * 2 + channel] = static_cast<std::int16_t>(a + (b - a) * mix);
            }
        }
    }

    bool Open() {
        if (output) {
            return true;
        }
        std::uint32_t result = 0;
        output = AudioCore::Horizon::CreateAudioOut(result);
        if (!output) {
            return false;
        }
        output_rate = AudioCore::Horizon::GetAudioOutSampleRate(output);
        if (output_rate == 0 || AudioCore::Horizon::GetAudioOutChannelCount(output) != 2 ||
            AudioCore::Horizon::StartAudioOut(output, &Fill, this) != 0) {
            AudioCore::Horizon::DestroyAudioOut(output);
            output = nullptr;
            return false;
        }
        return true;
    }
};

Player::Player() : impl{std::make_unique<Impl>()} {}

Player::~Player() {
    AudioCore::Horizon::DestroyAudioOut(impl->output);
}

void Player::Play(std::shared_ptr<const Sound> sound) {
    if (!sound || sound->samples.empty() || !impl->Open()) {
        return;
    }
    std::scoped_lock lock{impl->mutex};
    impl->position = 0;
    impl->step = static_cast<double>(sound->sample_rate) / impl->output_rate;
    impl->sound = std::move(sound);
}

void Player::Stop() {
    std::scoped_lock lock{impl->mutex};
    impl->sound.reset();
}

} // namespace SwitchFrontend::Banner
