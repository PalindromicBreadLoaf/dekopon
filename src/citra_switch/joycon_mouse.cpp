// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstdio>

#include "citra_switch/joycon_mouse.h"

namespace SwitchFrontend::JoyConMouse {
namespace {

constexpr s32 kAreaWidth = static_cast<s32>(MouseAreaWidth);
constexpr s32 kAreaHeight = kAreaWidth * 9 / 16;

constexpr s32 kEngageTravel = 64;

constexpr float kGripMinAccel = 0.85f;
constexpr float kGripMaxAccel = 1.15f;

constexpr u64 kGripGraceNs = 250'000'000;
constexpr u64 kIdleNs = 3'000'000'000;

enum class Grip {
    Unknown,
    Mouse,
    Other,
};

struct Device {
    HidNmouseHandle handle{};
    u64 sampling_number{};
    bool tracking{};
    s32 delta_x{};
    s32 delta_y{};
    s32 travel_x{};
    s32 travel_y{};
    u64 last_grip_ns{};
    Grip grip{Grip::Unknown};
};

PadPointer s_lifetime{};
bool s_ready{};
Side s_engaged{Side::None};
u64 s_last_active_ns{};
std::array<Device, 2> s_devices{};

Device& DeviceFor(Side side) {
    return s_devices[side == Side::Left ? 0 : 1];
}

Grip ReadGrip(const HidSixAxisSensorHandle& sensor, bool left) {
    HidSixAxisSensorState state{};
    if (hidGetSixAxisSensorStates(sensor, &state, 1) == 0) {
        return Grip::Unknown;
    }
    const auto& accel = state.acceleration;
    if (accel.x == 0.0f && accel.y == 0.0f && (accel.z == -1.0f || accel.z == 0.0f)) {
        return Grip::Unknown;
    }
    const float x = left ? accel.x : -accel.x;
    return x >= kGripMinAccel && x <= kGripMaxAccel ? Grip::Mouse : Grip::Other;
}

void ReadDevice(Device& device, const HidNmouseHandle* handle) {
    device.delta_x = 0;
    device.delta_y = 0;

    std::array<HidNmouseStateWithDelta, 16> states{};
    size_t total = 0;
    if (handle == nullptr ||
        R_FAILED(hidGetNmouseStatesWithDelta(*handle, states.data(), states.size(), &total)) ||
        total == 0) {
        device = {};
        return;
    }

    if (device.tracking && device.handle.handle == handle->handle) {
        for (size_t i = 0; i < std::min(total, states.size()); ++i) {
            if (states[i].sampling_number <= device.sampling_number) {
                break;
            }
            device.delta_x += states[i].delta_x;
            device.delta_y += states[i].delta_y;
        }
    } else {
        device = {.handle = *handle, .tracking = true};
    }
    device.sampling_number = states[0].sampling_number;
}

void ReadDevices() {
    std::array<HidNmouseHandle, HID_NMOUSE_HANDLES_PER_NPAD> handles{};
    s32 count = 0;
    if (R_FAILED(hidGetNmouseHandles(handles.data(), static_cast<s32>(handles.size()),
                                     HidNpadIdType_No1, &count))) {
        count = 0;
    }

    const HidNmouseHandle* left = nullptr;
    const HidNmouseHandle* right = nullptr;
    for (s32 i = 0; i < std::min(count, static_cast<s32>(handles.size())); ++i) {
        u32 types = 0;
        if (R_FAILED(hidGetNmouseTypeSet(handles[i], &types))) {
            continue;
        }
        if ((types & HidNmouseType_JoyLeft) != 0) {
            left = &handles[i];
        } else if ((types & HidNmouseType_JoyRight) != 0) {
            right = &handles[i];
        }
    }
    ReadDevice(DeviceFor(Side::Left), left);
    ReadDevice(DeviceFor(Side::Right), right);
}

bool UpdateTravel(Device& device, u64 now) {
    if (device.grip == Grip::Mouse) {
        device.last_grip_ns = now;
    }
    if (!device.tracking || device.grip == Grip::Other) {
        device.travel_x = 0;
        device.travel_y = 0;
        return false;
    }
    device.travel_x += device.delta_x;
    device.travel_y += device.delta_y;
    if (device.travel_x * device.travel_x + device.travel_y * device.travel_y <
        kEngageTravel * kEngageTravel) {
        return false;
    }
    device.travel_x = 0;
    device.travel_y = 0;
    return true;
}

bool ShouldRelease(const Device& device, bool idle, u64 now) {
    if (!device.tracking) {
        return true;
    }
    switch (device.grip) {
    case Grip::Mouse:
        return false;
    case Grip::Other:
        return now - device.last_grip_ns >= kGripGraceNs;
    case Grip::Unknown:
        return idle;
    }
    return true;
}

} // namespace

void Start() {
    s_engaged = Side::None;
    s_devices = {};
    s_ready = R_SUCCEEDED(padPointerInitialize(&s_lifetime, kAreaWidth, kAreaHeight));
    if (!s_ready) {
        std::printf("Warning: Joy-Con mouse unavailable.\n");
    }
}

void Stop() {
    if (s_ready) {
        padPointerExit(&s_lifetime);
        s_ready = false;
    }
    s_engaged = Side::None;
}

void Update(const PadState& pad, const HidSixAxisSensorHandle& left_sensor,
            const HidSixAxisSensorHandle& right_sensor, InputState& state) {
    constexpr u32 joycon_styles =
        HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight;
    if (!s_ready || !IsMouseTouchEnabled() || (padGetStyleSet(&pad) & joycon_styles) == 0) {
        s_engaged = Side::None;
        s_devices = {};
        return;
    }

    const u64 now = armTicksToNs(armGetSystemTick());
    ReadDevices();
    DeviceFor(Side::Left).grip = ReadGrip(left_sensor, true);
    DeviceFor(Side::Right).grip = ReadGrip(right_sensor, false);
    const bool left_moved = UpdateTravel(DeviceFor(Side::Left), now);
    const bool right_moved = UpdateTravel(DeviceFor(Side::Right), now);

    if (s_engaged != Side::None &&
        ShouldRelease(DeviceFor(s_engaged), now - s_last_active_ns >= kIdleNs, now)) {
        s_engaged = Side::None;
    }
    if (s_engaged == Side::None) {
        if (right_moved) {
            s_engaged = Side::Right;
        } else if (left_moved) {
            s_engaged = Side::Left;
        } else {
            return;
        }
        s_last_active_ns = now;
    }

    const bool left = s_engaged == Side::Left;
    const u64 click_mask = left ? ButtonMask(InputButton::L) | ButtonMask(InputButton::ZL)
                                : ButtonMask(InputButton::R) | ButtonMask(InputButton::ZR);
    const bool pressed = (state.buttons & click_mask) != 0;
    state.buttons &= ~click_mask;
    if (pressed || (left ? left_moved : right_moved)) {
        s_last_active_ns = now;
    }

    const Device& device = DeviceFor(s_engaged);
    state.mouse = {
        .engaged = true,
        .cursor_visible = now - s_last_active_ns < kIdleNs,
        .pressed = pressed,
        .delta_x = device.delta_x,
        .delta_y = device.delta_y,
    };
}

Side EngagedSide() {
    return s_engaged;
}

} // namespace SwitchFrontend::JoyConMouse
