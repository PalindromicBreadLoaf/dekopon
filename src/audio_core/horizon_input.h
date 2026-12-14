// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <mutex>
#include "audio_core/input.h"

namespace AudioCore {

namespace Horizon {
struct AudioIn;
}

class HorizonInput final : public Input {
public:
    HorizonInput() = default;
    ~HorizonInput() override;

    void StartSampling(const InputParameters& params) override;
    void StopSampling() override;
    bool IsSampling() override;
    void AdjustSampleRate(u32 sample_rate) override;
    Samples Read() override;

private:
    void Capture(const s16* input, std::size_t frames, u32 channels, u32 input_rate);

    Horizon::AudioIn* audio_in = nullptr;
    bool is_sampling = false;

    std::mutex mutex;
    Samples pending;
    u32 phase = 0;
    s32 sum = 0;
    s32 summed = 0;
};

} // namespace AudioCore
