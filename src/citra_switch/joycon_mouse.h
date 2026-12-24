// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <switch.h>

#include "citra_switch/input.h"

// Joy-Con 2 mouse sensors.
// For obvious reasons this is Switch 2-exclusive.
namespace SwitchFrontend::JoyConMouse {

enum class Side {
    None,
    Left,
    Right,
};

void Start();
void Stop();

void Update(const PadState& pad, const HidSixAxisSensorHandle& left_sensor,
            const HidSixAxisSensorHandle& right_sensor, InputState& state);

Side EngagedSide();

} // namespace SwitchFrontend::JoyConMouse
