// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#include <utility>
#include <switch.h>

#include "citra_switch/amiibo_session.h"
#include "citra_switch/bench.h"
#include "citra_switch/applets/swkbd.h"
#include "citra_switch/config.h"
#include "citra_switch/horizon_sampler.h"
#include "citra_switch/input.h"
#ifdef __SWITCH2__
#include "citra_switch/joycon_mouse.h"
#endif
#include "citra_switch/layout_editor.h"
#include "citra_switch/module_check.h"
#include "citra_switch/overlay_menu.h"
#include "citra_switch/shell/shell.h"
#include "citra_switch/usb_storage.h"
#include "common/horizon_clocks.h"
#include "common/horizon_profiling.h"
#include "common/horizon_thread.h"

namespace Common {
void StopAllThreadWorkers();
}

extern "C" {
u32 __nx_applet_type = AppletType_Application;
size_t __nx_heap_size = 0;
}

namespace {

constexpr std::array<std::pair<u64, SwitchFrontend::InputButton>, 20> button_map{{
    {HidNpadButton_A, SwitchFrontend::InputButton::A},
    {HidNpadButton_B, SwitchFrontend::InputButton::B},
    {HidNpadButton_X, SwitchFrontend::InputButton::X},
    {HidNpadButton_Y, SwitchFrontend::InputButton::Y},
    {HidNpadButton_Up, SwitchFrontend::InputButton::Up},
    {HidNpadButton_Down, SwitchFrontend::InputButton::Down},
    {HidNpadButton_Left, SwitchFrontend::InputButton::Left},
    {HidNpadButton_Right, SwitchFrontend::InputButton::Right},
    {HidNpadButton_L, SwitchFrontend::InputButton::L},
    {HidNpadButton_R, SwitchFrontend::InputButton::R},
    {HidNpadButton_Plus, SwitchFrontend::InputButton::Start},
    {HidNpadButton_Minus, SwitchFrontend::InputButton::Select},
    {HidNpadButton_ZL, SwitchFrontend::InputButton::ZL},
    {HidNpadButton_ZR, SwitchFrontend::InputButton::ZR},
    {HidNpadButton_StickL, SwitchFrontend::InputButton::L3},
    {HidNpadButton_StickR, SwitchFrontend::InputButton::R3},
    {HidNpadButton_StickRUp, SwitchFrontend::InputButton::RStickUp},
    {HidNpadButton_StickRDown, SwitchFrontend::InputButton::RStickDown},
    {HidNpadButton_StickRLeft, SwitchFrontend::InputButton::RStickLeft},
    {HidNpadButton_StickRRight, SwitchFrontend::InputButton::RStickRight},
}};

constexpr std::size_t kHandheldSensor = 0;
constexpr std::size_t kFullKeySensor = 1;
constexpr std::size_t kJoyDualLeftSensor = 2;
constexpr std::size_t kJoyDualRightSensor = 3;
constexpr std::size_t kJoyLeftSensor = 4;
constexpr std::size_t kJoyRightSensor = 5;
std::array<HidSixAxisSensorHandle, 6> six_axis_handles{};
bool seven_six_axis_initialized{};
bool seven_six_axis_started{};
PadState launcher_pad{};

void StartSixAxis() {
    hidGetSixAxisSensorHandles(&six_axis_handles[kHandheldSensor], 1, HidNpadIdType_Handheld,
                               HidNpadStyleTag_NpadHandheld);
    hidGetSixAxisSensorHandles(&six_axis_handles[kFullKeySensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadFullKey);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyDualLeftSensor], 2, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyDual);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyLeftSensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyLeft);
    hidGetSixAxisSensorHandles(&six_axis_handles[kJoyRightSensor], 1, HidNpadIdType_No1,
                               HidNpadStyleTag_NpadJoyRight);
    for (const HidSixAxisSensorHandle& handle : six_axis_handles) {
        hidStartSixAxisSensor(handle);
    }

    seven_six_axis_initialized = R_SUCCEEDED(hidInitializeSevenSixAxisSensor());
    if (seven_six_axis_initialized) {
        seven_six_axis_started = R_SUCCEEDED(hidStartSevenSixAxisSensor());
    }
}

void StopSixAxis() {
    if (seven_six_axis_started) {
        hidStopSevenSixAxisSensor();
        seven_six_axis_started = false;
    }
    if (seven_six_axis_initialized) {
        hidFinalizeSevenSixAxisSensor();
        seven_six_axis_initialized = false;
    }
    for (const HidSixAxisSensorHandle& handle : six_axis_handles) {
        hidStopSixAxisSensor(handle);
    }
}

SwitchFrontend::MotionState ReadSevenSixAxis() {
    if (!seven_six_axis_started) {
        return {};
    }

    HidSevenSixAxisSensorState sensor{};
    std::size_t count{};
    if (R_FAILED(hidGetSevenSixAxisSensorStates(&sensor, 1, &count)) || count == 0) {
        return {};
    }

    // Un-named libnx values that  map to acceleration, angular velocity, and orientation.
    return {
        .active = true,
        .accel_x = sensor.unk_x18[0],
        .accel_y = sensor.unk_x18[1],
        .accel_z = sensor.unk_x18[2],
        .gyro_x = sensor.unk_x18[3],
        .gyro_y = sensor.unk_x18[4],
        .gyro_z = sensor.unk_x18[5],
    };
}

SwitchFrontend::MotionState PollMotion(PadState& pad) {
    const SwitchFrontend::GyroSource source = SwitchFrontend::GetGyroSource();
    if (source == SwitchFrontend::GyroSource::Console) {
        return ReadSevenSixAxis();
    }

#ifdef __SWITCH2__
    using SwitchFrontend::JoyConMouse::Side;
    const Side mouse_side = SwitchFrontend::JoyConMouse::EngagedSide();
    const bool left_is_mouse = mouse_side == Side::Left;
    const bool right_is_mouse = mouse_side == Side::Right;
#else
    constexpr bool left_is_mouse = false;
    constexpr bool right_is_mouse = false;
#endif

    const u64 style_set = padGetStyleSet(&pad);
    // Some compatible Joy-Cons leave the Handheld motion data empty so give them (and old
    // firmwares), a fallback path.
    if ((style_set & HidNpadStyleTag_NpadHandheld) != 0 &&
        source == SwitchFrontend::GyroSource::Automatic) {
        const SwitchFrontend::MotionState motion = ReadSevenSixAxis();
        if (motion.active) {
            return motion;
        }
    }

    HidSixAxisSensorState sensor{};
    bool read = false;

    if ((style_set & HidNpadStyleTag_NpadHandheld) != 0) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kHandheldSensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadFullKey) != 0) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kFullKeySensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadJoyDual) != 0) {
        const u64 attributes = padGetAttributes(&pad);
        const bool left_connected =
            (attributes & HidNpadAttribute_IsLeftConnected) != 0 && !left_is_mouse;
        const bool right_connected =
            (attributes & HidNpadAttribute_IsRightConnected) != 0 && !right_is_mouse;
        if (source != SwitchFrontend::GyroSource::RightController && left_connected) {
            read = hidGetSixAxisSensorStates(six_axis_handles[kJoyDualLeftSensor], &sensor, 1) > 0;
        }
        if (!read && source != SwitchFrontend::GyroSource::LeftController && right_connected) {
            read = hidGetSixAxisSensorStates(six_axis_handles[kJoyDualRightSensor], &sensor, 1) > 0;
        }
    } else if ((style_set & HidNpadStyleTag_NpadJoyLeft) != 0 && !left_is_mouse &&
               source != SwitchFrontend::GyroSource::RightController) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kJoyLeftSensor], &sensor, 1) > 0;
    } else if ((style_set & HidNpadStyleTag_NpadJoyRight) != 0 && !right_is_mouse &&
               source != SwitchFrontend::GyroSource::LeftController) {
        read = hidGetSixAxisSensorStates(six_axis_handles[kJoyRightSensor], &sensor, 1) > 0;
    }

    if (!read) {
        return {};
    }
    return {
        .active = true,
        .accel_x = sensor.acceleration.x,
        .accel_y = sensor.acceleration.y,
        .accel_z = sensor.acceleration.z,
        .gyro_x = sensor.angular_velocity.x,
        .gyro_y = sensor.angular_velocity.y,
        .gyro_z = sensor.angular_velocity.z,
    };
}

// Reads the pad into `state` and returns the raw buttons held mask.
// Forwarding the state to the guest is left to the caller so it can withhold input while the quick menu is up.
u64 PollInput(PadState& pad, SwitchFrontend::InputState& state) {
    padUpdate(&pad);
    const u64 held = padGetButtons(&pad);
    const HidAnalogStickState left = padGetStickPos(&pad, 0);
    const HidAnalogStickState right = padGetStickPos(&pad, 1);

    state = SwitchFrontend::InputState{
        .left_x = left.x,
        .left_y = left.y,
        .right_x = right.x,
        .right_y = right.y,
    };
    for (const auto& [source, target] : button_map) {
        if ((held & source) != 0) {
            state.buttons |= SwitchFrontend::ButtonMask(target);
        }
    }

#ifdef __SWITCH2__
    const bool dual = (padGetStyleSet(&pad) & HidNpadStyleTag_NpadJoyDual) != 0;
    SwitchFrontend::JoyConMouse::Update(
        pad, six_axis_handles[dual ? kJoyDualLeftSensor : kJoyLeftSensor],
        six_axis_handles[dual ? kJoyDualRightSensor : kJoyRightSensor], state);
#endif
    state.motion = PollMotion(pad);

    HidTouchScreenState touch{};
    if (hidGetTouchScreenStates(&touch, 1) != 0 && touch.count > 0) {
        state.touch_pressed = true;
        state.touch_x = touch.touches[0].x;
        state.touch_y = touch.touches[0].y;
    }
    return held;
}

void RunGame(PadState& pad, const std::string& rom) {
    if (!SwitchFrontend::CreateWindow(nwindowGetDefault())) {
        std::printf("EmuWindow no worky.\n");
        SwitchFrontend::SetShellNotice("Couldn't create the render window");
        return;
    }

    // Each game always starts with the touch pointer off and the quick menu closed.
    SwitchFrontend::ResetPointer();

    if (SwitchFrontend::BootRom(rom)) {
        SwitchFrontend::Bench::OnGameStarted();
        u64 prev_held = 0;
        u64 prev_input = 0;
        bool prev_menu_open = false;
        bool prev_fast_forward = false;
        u64 suppressed_input = 0;
        u64 chord_wait_buttons = 0;
        u64 chord_wait_tick = 0;
        u64 chord_replay_buttons = 0;
        u64 chord_replay_tick = 0;
        while (appletMainLoop()) {
#ifdef __SWITCH2__
            Common::Horizon::Clocks::Maintain();
#endif
            // Blocks
            SwitchFrontend::PumpKeyboard();

            SwitchFrontend::UpdateDisplayMode();

            SwitchFrontend::InputState state;
            const u64 held = PollInput(pad, state);
            const u64 pressed = held & ~prev_held;
            // Emulator actions are edge-detected in the remappable InputButton space.
            const u64 input_pressed = state.buttons & ~prev_input;

            // The +/- chord toggles the in-game quick menu.
            constexpr u64 chord = HidNpadButton_Plus | HidNpadButton_Minus;
            const bool chord_edge = (held & chord) == chord && (prev_held & chord) != chord;
            if (chord_edge) {
                SwitchFrontend::ToggleQuickMenu();
            }

            const bool menu_open = SwitchFrontend::IsQuickMenuOpen();

            // Kinda funky workaround to prevent the menu press from reaching the running game.
            if (prev_menu_open && !menu_open) {
                suppressed_input = state.buttons;
            }
            suppressed_input &= state.buttons;
            prev_menu_open = menu_open;

            const u64 now = armGetSystemTick();
            const u64 chord_grace = armNsToTicks(100'000'000);
            const u64 lone_chord = held & chord;
            if (lone_chord == 0 || lone_chord == chord) {
                if (chord_wait_buttons != 0 && lone_chord == 0 && !menu_open &&
                    now - chord_wait_tick < chord_grace) {
                    chord_replay_buttons = chord_wait_buttons;
                    chord_replay_tick = now;
                }
                chord_wait_buttons = 0;
            } else if ((prev_held & chord) == 0) {
                chord_wait_buttons = lone_chord;
                chord_wait_tick = now;
            }
            const bool chord_waiting =
                chord_wait_buttons != 0 && now - chord_wait_tick < chord_grace;
            if (chord_replay_buttons != 0 && now - chord_replay_tick >= chord_grace) {
                chord_replay_buttons = 0;
            }
            const auto chord_input = [](u64 npad) {
                u64 buttons = 0;
                for (const auto& [source, target] : button_map) {
                    if ((npad & source) != 0) {
                        buttons |= SwitchFrontend::ButtonMask(target);
                    }
                }
                return buttons;
            };

            // While the menu is up the guest sees neutral input.
            SwitchFrontend::InputState guest_state = state;
            guest_state.buttons &= ~suppressed_input;
            if (chord_waiting) {
                guest_state.buttons &= ~chord_input(chord_wait_buttons);
            }
            guest_state.buttons |= chord_input(chord_replay_buttons);
            SwitchFrontend::UpdateInput(menu_open || chord_edge ? SwitchFrontend::InputState{}
                                                                : guest_state);

            if (menu_open && !chord_edge && SwitchFrontend::IsLayoutEditorActive()) {
                namespace Btn = SwitchFrontend::EditorButton;
                const auto bits = [](u64 buttons) {
                    struct Map {
                        u64 source;
                        std::uint32_t bit;
                    };
                    constexpr Map map[] = {
                        {HidNpadButton_Up, Btn::Up},     {HidNpadButton_Down, Btn::Down},
                        {HidNpadButton_Left, Btn::Left}, {HidNpadButton_Right, Btn::Right},
                        {HidNpadButton_A, Btn::A},       {HidNpadButton_B, Btn::B},
                        {HidNpadButton_X, Btn::X},       {HidNpadButton_Y, Btn::Y},
                        {HidNpadButton_L, Btn::L},       {HidNpadButton_R, Btn::R},
                        {HidNpadButton_ZL, Btn::ZL},     {HidNpadButton_ZR, Btn::ZR},
                        {HidNpadButton_Plus, Btn::Plus},
                    };
                    std::uint32_t out = 0;
                    for (const Map& m : map) {
                        if ((buttons & m.source) != 0) {
                            out |= m.bit;
                        }
                    }
                    return out;
                };
#ifdef __SWITCH2__
                constexpr float kTouchW = 1920.0f;
                constexpr float kTouchH = 1080.0f;
#else
                constexpr float kTouchW = 1280.0f;
                constexpr float kTouchH = 720.0f;
#endif
                SwitchFrontend::UpdateLayoutEditor({
                    .touching = state.touch_pressed,
                    .touch_x = static_cast<float>(state.touch_x) / kTouchW,
                    .touch_y = static_cast<float>(state.touch_y) / kTouchH,
                    .held = bits(held),
                    .pressed = bits(pressed),
                });
            } else if (menu_open && !chord_edge) {
                const SwitchFrontend::MenuDirections dpad = SwitchFrontend::RotateMenuDirections({
                    .up = (pressed & HidNpadButton_Up) != 0,
                    .down = (pressed & HidNpadButton_Down) != 0,
                    .left = (pressed & HidNpadButton_Left) != 0,
                    .right = (pressed & HidNpadButton_Right) != 0,
                });
                const SwitchFrontend::MenuDirections stick = SwitchFrontend::RotateMenuDirections({
                    .up = (pressed & HidNpadButton_StickLUp) != 0,
                    .down = (pressed & HidNpadButton_StickLDown) != 0,
                    .left = (pressed & HidNpadButton_StickLLeft) != 0,
                    .right = (pressed & HidNpadButton_StickLRight) != 0,
                });
                const SwitchFrontend::QuickMenuNav nav{
                    .up = dpad.up || stick.up,
                    .down = dpad.down || stick.down,
                    .left = dpad.left,
                    .right = dpad.right,
                    .confirm = (pressed & HidNpadButton_A) != 0,
                    .cancel = (pressed & HidNpadButton_B) != 0,
                    .alt = (pressed & HidNpadButton_X) != 0,
                    .alt2 = (pressed & HidNpadButton_Y) != 0,
                    .tab_prev = (pressed & HidNpadButton_L) != 0,
                    .tab_next = (pressed & HidNpadButton_R) != 0,
                    .page_prev = (pressed & HidNpadButton_ZL) != 0,
                    .page_next = (pressed & HidNpadButton_ZR) != 0,
                };
                if (SwitchFrontend::UpdateQuickMenu(nav) ==
                    SwitchFrontend::QuickMenuAction::ExitGame) {
                    break;
                }
            } else if (!menu_open) {
                using SwitchFrontend::ButtonMask;
                using SwitchFrontend::GetMapping;
                using SwitchFrontend::MappableControl;
                // The button bound to Cycle Screen Layout (R3 by default) steps the layout.
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::CycleLayout))) != 0) {
                    SwitchFrontend::CycleScreenLayout();
                }
                // The button bound to Toggle Touch Pointer (L3 by default) toggles pointer mode.
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::TogglePointer))) != 0) {
                    SwitchFrontend::TogglePointerMode();
                }
                // The button bound to Swap Screens (unbound by default) flips the two screens.
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::SwapScreens))) != 0) {
                    SwitchFrontend::ToggleSwapScreens();
                }
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::QuickSave))) != 0) {
                    SwitchFrontend::QuickSaveState();
                }
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::QuickLoad))) != 0) {
                    SwitchFrontend::QuickLoadState();
                }
                if ((input_pressed & ButtonMask(GetMapping(MappableControl::OpenQuickMenu))) !=
                    0) {
                    SwitchFrontend::OpenQuickMenu();
                }
            }

            const bool fast_forward =
                !menu_open &&
                (state.buttons & SwitchFrontend::ButtonMask(SwitchFrontend::GetMapping(
                                     SwitchFrontend::MappableControl::FastForward))) != 0;
            if (fast_forward != prev_fast_forward) {
                SwitchFrontend::SetFastForward(fast_forward);
                prev_fast_forward = fast_forward;
            }

            SwitchFrontend::UpdateRealAmiibo();

            prev_held = held;
            prev_input = state.buttons;
            if (!SwitchFrontend::IsRunning() || SwitchFrontend::Bench::Tick()) {
                break;
            }
            // The async GPU thread shares core 0 with this loop.
            svcSleepThread(4'000'000);
        }
        SwitchFrontend::SetFastForward(false);
        SwitchFrontend::EndRealAmiibo();
        SwitchFrontend::ShutdownProfileCapture();
        SwitchFrontend::StopRom();
        if (SwitchFrontend::ArticDisconnected()) {
            SwitchFrontend::SetShellNotice(
                "Artic connection failed. Please check the address and tool/server version");
        } else if (SwitchFrontend::NeedsNew3ds()) {
            SwitchFrontend::SetShellNotice(
                "This game needs only runs on a new3DS. Turn on new3DS Mode in its game settings");
        } else if (SwitchFrontend::LoadFailed()) {
            SwitchFrontend::SetShellNotice("Couldn't launch. Please check your ROM and verify it's decrypted");
        } else if (rom.starts_with("articinio://") || rom.starts_with("articinin://")) {
            const auto installed = SwitchFrontend::GetSystemFileSetupState();
            const bool complete =
                rom.starts_with("articinio://") ? installed.old3ds : installed.new3ds;
            SwitchFrontend::SetShellNotice(
                complete ? "System-file setup completed"
                         : "System-file setup stopped before all files were installed");
        }
    } else {
        SwitchFrontend::SetShellNotice("Couldn't launch. ROM not loadable");
    }

    // Make sure a lingering overlay never survives into the next game or the library menu.
    SwitchFrontend::CloseQuickMenu();
    SwitchFrontend::DestroyWindow();
}

} // namespace

namespace SwitchFrontend {

MotionState PollLauncherMotion() {
    padUpdate(&launcher_pad);
    return PollMotion(launcher_pad);
}

} // namespace SwitchFrontend

int main(int argc, char* argv[]) {
    const bool have_socket = R_SUCCEEDED(socketInitializeDefault());
    if (have_socket) {
        nxlinkStdio();
    }
    std::set_terminate([] {
        if (FILE* file = fopen("sdmc:/switch/dekopon/log/assert.txt", "a")) {
            if (const std::exception_ptr current = std::current_exception()) {
                try {
                    std::rethrow_exception(current);
                } catch (const std::exception& e) {
                    std::fprintf(file, "terminate: %s\n", e.what());
                } catch (...) {
                    std::fprintf(file, "terminate: unknown exception\n");
                }
            } else {
                std::fprintf(file, "terminate: no active exception\n");
            }
            std::fclose(file);
        }
        std::abort();
    });
    const bool have_romfs = R_SUCCEEDED(romfsInit());
    if (!have_romfs) {
        std::printf("Warning: romfsInit() failed.\n");
    }
    if (!Common::Horizon::PinCurrentThread(Common::Horizon::CoreFrontend)) {
        std::printf("Warning: failed to pin frontend thread to core 0.\n");
    }
    Common::HorizonProfiling::RegisterCurrentThread("Main");

    if (!SwitchFrontend::InitUsbStorage()) {
        std::printf("Warning: %s\n", SwitchFrontend::UsbStorageError().c_str());
    }

    // Resolve SD-card dirs and create folders/files if not present
    const int launch_count = SwitchFrontend::Bootstrap();
    std::printf("FS & logging up (launch #%d). Logs are located at sdmc:/switch/dekopon/log/\n",
                launch_count);

    if (!SwitchFrontend::ProbeJitAvailable()) {
        SwitchFrontend::SetShellNotice(
            "Applet mode: JIT unavailable. Relaunch dekopon via Album + R.");
    }

    const SwitchFrontend::ModuleCheck modules = SwitchFrontend::CheckRuntimeModules();
    if (!modules.error.empty()) {
        SwitchFrontend::SetShellNotice(modules.error);
    }

    PadState pad;
#ifdef __SWITCH2__
    if (R_FAILED(hidSetTouchScreenOutputRanges(1920, 1080))) {
        std::printf("Warning: could not set the touch screen range.\n");
    }
#endif
    hidInitializeTouchScreen();

    SwitchFrontend::InitializeInput();

    std::string pending_rom = (argc > 1 && argv[1] != nullptr) ? argv[1] : std::string{};
    if (!modules.can_run_games) {
        pending_rom.clear();
    }

    while (appletMainLoop()) {
        std::string rom;
        if (!pending_rom.empty()) {
            rom = std::move(pending_rom);
            pending_rom.clear();
        } else if (auto bench_rom = SwitchFrontend::Bench::TakePending()) {
            rom = std::move(*bench_rom);
        } else {
            padInitializeDefault(&launcher_pad);
            StartSixAxis();
            std::optional<std::string> choice = SwitchFrontend::RunShell();
            StopSixAxis();
            if (!choice) {
                break;
            }
            rom = std::move(*choice);
        }

        if (rom.empty()) {
            continue;
        }

        padConfigureInput(1, HidNpadStyleSet_NpadStandard);
        padInitializeDefault(&pad);
        StartSixAxis();
#ifdef __SWITCH2__
        SwitchFrontend::JoyConMouse::Start();
#endif
        RunGame(pad, rom);
#ifdef __SWITCH2__
        SwitchFrontend::JoyConMouse::Stop();
#endif
        SwitchFrontend::Bench::OnGameStopped();
        StopSixAxis();
    }

    SwitchFrontend::ShutdownProfileCapture();
    SwitchFrontend::ShutdownInput();
    SwitchFrontend::Shutdown();
    Common::StopAllThreadWorkers();
    SwitchFrontend::ShutdownUsbStorage();
    if (have_romfs) {
        romfsExit();
    }
    if (have_socket) {
        socketExit();
    }
    return 0;
}
