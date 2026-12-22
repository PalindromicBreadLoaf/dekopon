// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>

#include "citra_switch/banner/banner_spin.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr float FramesPerSecond = 60.0f;
constexpr float IdleDegrees = 0.6f;
constexpr float BoostDegrees = 3.6f;
constexpr float BoostDecay = 0.99f;

constexpr float MaxBoostDegrees = 4 * BoostDegrees;

constexpr float ShakeThreshold = 0.8f;
constexpr float RestThreshold = 0.4f;
constexpr float GravitySeconds = 0.5f;
constexpr float MinBoostInterval = 0.12f;

float Dot(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

} // namespace

void Spin::Reset() {
    degrees = 0;
    boost = 0;
}

void Spin::Boost() {
    boost = std::min(boost + BoostDegrees, MaxBoostDegrees);
}

void Spin::Feed(const MotionState& motion, float seconds) {
    if (!motion.active) {
        has_gravity = false;
        return;
    }
    const std::array<float, 3> accel{motion.accel_x, motion.accel_y, motion.accel_z};
    if (!has_gravity) {
        gravity = accel;
        has_gravity = true;
        return;
    }
    const float follow = 1.0f - std::exp(-seconds / GravitySeconds);
    std::array<float, 3> jolt;
    for (std::size_t i = 0; i < 3; ++i) {
        gravity[i] += (accel[i] - gravity[i]) * follow;
        jolt[i] = accel[i] - gravity[i];
    }

    since_boost += seconds;
    const float strength = std::sqrt(Dot(jolt, jolt));
    armed = armed || strength < RestThreshold || Dot(jolt, last_jolt) < 0;
    if (armed && strength > ShakeThreshold && since_boost >= MinBoostInterval) {
        Boost();
        last_jolt = jolt;
        armed = false;
        since_boost = 0;
    }
}

void Spin::Advance(float seconds) {
    const float frames = seconds * FramesPerSecond;
    const float kept = std::pow(BoostDecay, frames);
    degrees -= IdleDegrees * frames + boost * (1.0f - kept) / -std::log(BoostDecay);
    degrees = std::fmod(degrees, 360.0f);
    boost *= kept;
}

float Spin::Angle() const {
    return degrees * 0.01745329252f;
}

} // namespace SwitchFrontend::Banner
