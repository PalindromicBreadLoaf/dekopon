// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

namespace AudioCore::Horizon {

struct AudioIn;
using CaptureCallback = void (*)(void* user_data, const std::int16_t* input, std::size_t frames,
                                 std::uint32_t channels, std::uint32_t sample_rate);

AudioIn* OpenAudioIn(CaptureCallback callback, void* user_data, std::uint32_t& result);
void CloseAudioIn(AudioIn* audio_in);

} // namespace AudioCore::Horizon
