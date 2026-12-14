// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "audio_core/horizon_audio_in.h"
#include "audio_core/horizon_input.h"
#include "common/logging/log.h"

namespace AudioCore {

HorizonInput::~HorizonInput() {
    StopSampling();
}

void HorizonInput::StartSampling(const InputParameters& params) {
    if (is_sampling) {
        return;
    }
    parameters = params;
    pending.clear();
    phase = 0;
    sum = 0;
    summed = 0;
    is_sampling = true;

    u32 result = 0;
    audio_in = Horizon::OpenAudioIn(
        [](void* user_data, const s16* input, std::size_t frames, u32 channels, u32 input_rate) {
            static_cast<HorizonInput*>(user_data)->Capture(input, frames, channels, input_rate);
        },
        this, result);
    if (audio_in == nullptr) {
        LOG_ERROR(Audio, "Could not open the microphone: {:#010x}", result);
    }
}

void HorizonInput::StopSampling() {
    Horizon::CloseAudioIn(audio_in);
    audio_in = nullptr;
    is_sampling = false;
}

bool HorizonInput::IsSampling() {
    return is_sampling;
}

void HorizonInput::AdjustSampleRate(u32 sample_rate) {
    std::scoped_lock lock{mutex};
    parameters.sample_rate = sample_rate;
    pending.clear();
    phase = 0;
    sum = 0;
    summed = 0;
}

Samples HorizonInput::Read() {
    Samples samples;
    std::scoped_lock lock{mutex};
    samples.swap(pending);
    return samples;
}

void HorizonInput::Capture(const s16* input, std::size_t frames, u32 channels, u32 input_rate) {
    std::scoped_lock lock{mutex};
    const bool is_signed = parameters.sign == Signedness::Signed;
    const bool is_8_bit = parameters.sample_size == 8;

    for (std::size_t frame = 0; frame < frames; ++frame) {
        for (u32 channel = 0; channel < channels; ++channel) {
            sum += input[frame * channels + channel];
        }
        summed += static_cast<s32>(channels);

        phase += parameters.sample_rate;
        if (phase < input_rate) {
            continue;
        }
        phase -= input_rate;

        u16 sample = static_cast<u16>(sum / summed);
        sum = 0;
        summed = 0;
        if (!is_signed) {
            sample ^= 0x8000;
        }
        if (!is_8_bit) {
            pending.push_back(static_cast<u8>(sample));
        }
        pending.push_back(static_cast<u8>(sample >> 8));
    }

    const std::size_t limit = parameters.sample_rate / 10 * (is_8_bit ? 1 : 2);
    if (pending.size() > limit) {
        const std::size_t excess = pending.size() - limit;
        pending.erase(pending.begin(), pending.begin() + (excess + (excess & 1)));
    }
}

} // namespace AudioCore
