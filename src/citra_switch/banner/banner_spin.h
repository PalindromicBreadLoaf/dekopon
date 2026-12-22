// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>

#include "citra_switch/input.h"

namespace SwitchFrontend::Banner {

/// I only just learned that blowing into the microphone is what spun 3DS titles
/// on the menu. I thought it was shaking the device. Well I've done this now so
/// I'm keeping it. We don't have a microphone anyways.
class Spin {
public:
    void Reset();

    void Feed(const MotionState& motion, float seconds);

    void Advance(float seconds);

    /// radians
    float Angle() const;

private:
    void Boost();

    float degrees{};
    float boost{};

    std::array<float, 3> gravity{};
    std::array<float, 3> last_jolt{};
    bool has_gravity{};
    bool armed{true};
    float since_boost{};
};

} // namespace SwitchFrontend::Banner
