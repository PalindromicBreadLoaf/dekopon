// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <vector>
#include <type_traits>

#include "common/deko3d_name.h"
#include "audio_core/dsp_interface.h"
#include "citra_switch/config.h"
#include "citra_switch/input.h"
#include "citra_switch/layout_editor.h"
#include "citra_switch/menu_data.h"
#include "citra_switch/overlay_menu.h"
#include "citra_switch/settings_menu.h"
#include "citra_switch/settings_registry.h"
#include "citra_switch/updater.h"
#include "common/horizon_clocks.h"
#include "common/settings.h"
#include "common/vulkan_module.h"
#include "core/core.h"
#include "core/core_timing.h"
#ifdef __SWITCH2__
#include "core/hle/service/mic/mic_u.h"
#endif
#ifdef ENABLE_LSFG
#include "video_core/frame_generation.h"
#endif

namespace SwitchFrontend {

namespace {

std::string BoolText(bool on) {
    return on ? "On" : "Off";
}

// Ordered to match Service::CFG::SystemLanguage.
constexpr std::array<const char*, 12> kLanguageNames{
    "Japanese",           "English", "French", "German",     "Italian", "Spanish",
    "Simplified Chinese", "Korean",  "Dutch",  "Portuguese", "Russian", "Traditional Chinese"};

// Ordered to match the SMDH region list.
constexpr std::array<const char*, 8> kRegionNames{"Auto",      "Japan", "USA",   "Europe",
                                                  "Australia", "China", "Korea", "Taiwan"};

// Ordered to match Service::CFG::SoundOutputMode.
constexpr std::array<const char*, 3> kSoundOutputNames{"Mono", "Stereo", "Surround"};

constexpr std::array<const char*, 12> kMonthNames{"January",   "February", "March",    "April",
                                                  "May",       "June",     "July",     "August",
                                                  "September", "October",  "November", "December"};

constexpr std::array<const char*, 2> kInitClockNames{"System time", "Fixed time"};

// Ordered to match Settings::InitTicks.
constexpr std::array<const char*, 2> kInitTicksNames{"Random", "Fixed"};

constexpr std::array<const char*, 6> kTextureFilterNames{"None",       "Anime4K", "Bicubic",
                                                         "ScaleForce", "xBRZ",    "MMPX"};

constexpr std::array<const char*, 3> kTextureSamplingNames{"Game controlled", "Nearest neighbour",
                                                           "Linear"};

constexpr std::array<const char*, 5> kAnisotropyNames{"Off", "2x", "4x", "8x", "16x"};

constexpr std::array<const char*, 3> kAudioEmulationNames{"HLE", "LLE", "LLE (multithreaded)"};

constexpr std::array<const char*, 7> kStereoNames{
    "Off",        "Side by side",       "Side by side (full)", "Anaglyph",
    "Interlaced", "Reverse interlaced", "Nintendo Labo VR"};

constexpr std::array<const char*, 2> kMonoEyeNames{"Left eye", "Right eye"};

// Matches Settings::SmallScreenPosition.
constexpr std::array<const char*, 8> kOverlayPositionNames{
    "Top right",   "Middle right", "Bottom right", "Top left",
    "Middle left", "Bottom left",  "Top centre",   "Bottom centre"};

#ifndef __SWITCH2__
constexpr std::array<const char*, NumClockProfiles> kClockProfileNames{
    "Stock (RAM 1331 MHz)", "RAM 1600 MHz", "RAM 1600 MHz + GPU 460 MHz", "Don't change"};
#endif
constexpr std::array<const char*, 2> kUpdateChannelNames{"Stable", "Prerelease"};

constexpr std::array kGraphicsApis{
#ifdef ENABLE_SOFTWARE_RENDERER
    Settings::GraphicsAPI::Software,
#endif
#ifdef ENABLE_OPENGL
    Settings::GraphicsAPI::OpenGL,
#endif
#ifdef ENABLE_VULKAN
    Settings::GraphicsAPI::Vulkan,
#endif
#ifdef ENABLE_DEKO3D
    Settings::GraphicsAPI::Deko3D,
#endif
};

const char* GraphicsApiName(Settings::GraphicsAPI api) {
    switch (api) {
    case Settings::GraphicsAPI::Software:
        return "Software";
    case Settings::GraphicsAPI::OpenGL:
        return "OpenGL";
    case Settings::GraphicsAPI::Vulkan:
        return "Vulkan";
    case Settings::GraphicsAPI::Deko3D:
        return DEKO3D_NAME;
    default:
        return "Unknown";
    }
}

std::uint64_t s_shader_cache_size = 0;
std::array<std::string, static_cast<std::size_t>(UniqueDataFile::Count)> s_unique_data_status;

// config.ini text conversions.

std::string ToText(bool value) {
    return value ? "true" : "false";
}

std::string ToText(const std::string& value) {
    return value;
}

template <typename T>
std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>, std::string> ToText(T value) {
    std::ostringstream ss;
    if constexpr (std::is_enum_v<T>) {
        ss << static_cast<long long>(value);
    } else {
        ss << value;
    }
    return ss.str();
}

bool FromText(std::string_view text, bool fallback) {
    std::string lower;
    lower.reserve(text.size());
    for (const char c : text) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower == "true" || lower == "yes" || lower == "on" || lower == "1") {
        return true;
    }
    if (lower == "false" || lower == "no" || lower == "off" || lower == "0") {
        return false;
    }
    return fallback;
}

std::string FromText(std::string_view text, const std::string& fallback) {
    return text.empty() ? fallback : std::string{text};
}

template <typename T>
std::enable_if_t<std::is_arithmetic_v<T> || std::is_enum_v<T>, T> FromText(std::string_view text,
                                                                          T fallback) {
    std::istringstream ss{std::string{text}};
    if constexpr (std::is_enum_v<T>) {
        long long raw = 0;
        return ss >> raw ? static_cast<T>(raw) : fallback;
    } else {
        T value{};
        return ss >> value ? value : fallback;
    }
}

template <typename S>
using ValueOf = std::decay_t<decltype(std::declval<S&>().GetValue())>;

// Binds config.ini round-tripping to a Settings::values member, taking the key from its label.
template <typename S>
void Persist(SettingEntry& entry, S& setting) {
    using T = ValueOf<S>;
    entry.id = setting.GetLabel().c_str();
    entry.save = [&setting] { return ToText(setting.GetValue()); };
    entry.default_text = [&setting] { return ToText(setting.GetDefault()); };
    entry.load = [&setting](std::string_view text) {
        setting = FromText(text, static_cast<T>(setting.GetValue()));
    };
    if constexpr (requires { setting.UsingGlobal(); }) {
        entry.using_global = [&setting] { return setting.UsingGlobal(); };
        entry.save_global = [&setting] { return ToText(setting.GetValue(true)); };
        entry.set_global = [&setting](bool global) {
            if (!global && setting.UsingGlobal()) {
                const T seed = static_cast<T>(setting.GetValue(true));
                setting.SetGlobal(false);
                setting = seed;
                return;
            }
            setting.SetGlobal(global);
        };
    }
}

// Same, for a value the frontend keeps outside Settings::values.
template <typename T, typename Get, typename Set>
void PersistLocal(SettingEntry& entry, const char* id, Get get, Set set, T fallback) {
    entry.id = id;
    entry.save = [get] { return ToText(static_cast<T>(get())); };
    entry.default_text = [fallback] { return ToText(fallback); };
    entry.load = [get, set](std::string_view text) { set(FromText(text, static_cast<T>(get()))); };
}

SettingEntry Base(const Meta& meta) {
    SettingEntry entry;
    entry.label = meta.label;
    entry.description = meta.description;
    entry.flags = meta.flags;
    entry.quick = meta.quick;
    return entry;
}

template <typename S>
SettingEntry Toggle(const Meta& meta, S& setting) {
    SettingEntry entry = Base(meta);
    const auto get = [&setting] { return static_cast<bool>(setting.GetValue()); };
    entry.value = [get] { return BoolText(get()); };
    entry.step = [&setting](int dir) { setting = dir > 0; };
    entry.boolean = get;
    Persist(entry, setting);
    return entry;
}

template <typename S>
SettingEntry Number(const Meta& meta, S& setting, int lo, int hi, int step,
                    const char* suffix = "") {
    SettingEntry entry = Base(meta);
    entry.value = [&setting, suffix] {
        return std::to_string(static_cast<int>(setting.GetValue())) + suffix;
    };
    entry.step = [&setting, lo, hi, step](int dir) {
        setting = static_cast<ValueOf<S>>(
            std::clamp(static_cast<int>(setting.GetValue()) + dir * step, lo, hi));
    };
    Persist(entry, setting);
    return entry;
}

template <typename S, std::size_t N>
SettingEntry Choice(const Meta& meta, S& setting, const std::array<const char*, N>& names) {
    SettingEntry entry = Base(meta);
    entry.value = [&setting, &names] {
        const auto index = static_cast<std::size_t>(setting.GetValue());
        return std::string{index < names.size() ? names[index] : "Unknown"};
    };
    entry.step = [&setting, &names](int dir) {
        setting = static_cast<ValueOf<S>>(
            std::clamp(static_cast<int>(setting.GetValue()) + dir, 0, static_cast<int>(N) - 1));
    };
    Persist(entry, setting);
    return entry;
}

template <typename S>
SettingEntry Percent(const Meta& meta, S& setting, int lo, int hi, int step) {
    SettingEntry entry = Base(meta);
    const auto as_percent = [](float value) {
        return static_cast<int>(std::lround(value * 100.0f));
    };
    entry.value = [&setting, as_percent] {
        return std::to_string(as_percent(setting.GetValue())) + "%";
    };
    entry.step = [&setting, as_percent, lo, hi, step](int dir) {
        setting =
            static_cast<float>(std::clamp(as_percent(setting.GetValue()) + dir * step, lo, hi)) /
            100.0f;
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry ColorChannel(const Meta& meta, Settings::SwitchableSetting<float>& setting) {
    SettingEntry entry = Base(meta);
    const auto as_byte = [](float value) { return static_cast<int>(std::lround(value * 255.0f)); };
    entry.value = [&setting, as_byte] { return std::to_string(as_byte(setting.GetValue())); };
    entry.step = [&setting, as_byte](int dir) {
        setting = static_cast<float>(std::clamp(as_byte(setting.GetValue()) + dir * 8, 0, 255)) /
                  255.0f;
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry Modal(const Meta& meta, SettingsModal modal, std::function<std::string()> value) {
    SettingEntry entry = Base(meta);
    entry.id = meta.label;
    entry.modal = modal;
    entry.value = std::move(value);
    return entry;
}

template <typename S>
SettingEntry PersistedModal(const Meta& meta, SettingsModal modal, S& setting,
                            std::function<std::string()> value) {
    SettingEntry entry = Modal(meta, modal, std::move(value));
    Persist(entry, setting);
    return entry;
}

SettingEntry LocalBool(const char* id, const Meta& meta, bool (*get)(), void (*set)(bool),
                       bool fallback) {
    SettingEntry entry = Base(meta);
    entry.value = [get] { return BoolText(get()); };
    entry.step = [set](int dir) { set(dir > 0); };
    entry.boolean = [get] { return get(); };
    PersistLocal<bool>(entry, id, get, set, fallback);
    return entry;
}

SettingEntry LocalNumber(const char* id, const Meta& meta, std::function<int()> get,
                         std::function<void(int)> set, int fallback, int lo, int hi, int step,
                         const char* suffix = "") {
    SettingEntry entry = Base(meta);
    entry.value = [get, suffix] { return std::to_string(get()) + suffix; };
    entry.step = [get, set, lo, hi, step](int dir) {
        set(std::clamp(get() + dir * step, lo, hi));
    };
    PersistLocal<int>(entry, id, get, set, fallback);
    return entry;
}

#ifdef __SWITCH2__
// In kHz so rates like 1331.2 MHz survive.
SettingEntry ClockEntry(const char* id, const Meta& meta, Common::Horizon::Clocks::Domain domain) {
    namespace Clocks = Common::Horizon::Clocks;

    const auto get = [domain] { return static_cast<int>(Clocks::GetOverride(domain) / 1000); };
    const auto set = [domain](int khz) {
        Clocks::SetOverride(domain, static_cast<std::uint32_t>(std::max(khz, 0)) * 1000);
    };

    SettingEntry entry = Base(meta);
    entry.value = [domain, get] {
        char text[48];
        const int khz = get();
        if (khz == 0) {
            std::snprintf(text, sizeof(text), "Stock (%.1f MHz)",
                          static_cast<double>(Clocks::GetStockRate(domain)) / 1e6);
        } else {
            std::snprintf(text, sizeof(text), "%.1f MHz", khz / 1000.0);
        }
        return std::string{text};
    };
    const auto choices = [domain] {
        std::vector<int> khz_choices{0};
        for (const std::uint32_t hz : Clocks::GetRates(domain)) {
            if (domain != Clocks::Domain::Cpu || hz >= Clocks::MinCpuOverrideHz) {
                khz_choices.push_back(static_cast<int>(hz / 1000));
            }
        }
        return khz_choices;
    };
    const auto nearest_index = [get, choices] {
        const std::vector<int> khz_choices = choices();
        const auto nearest = std::ranges::min_element(
            khz_choices, {}, [current = get()](int khz) { return std::abs(khz - current); });
        return static_cast<int>(nearest - khz_choices.begin());
    };
    entry.step = [set, choices, nearest_index](int dir) {
        const std::vector<int> khz_choices = choices();
        set(khz_choices[static_cast<std::size_t>(
            std::clamp(nearest_index() + dir, 0, static_cast<int>(khz_choices.size()) - 1))]);
    };
    entry.options = [domain, choices] {
        std::vector<std::string> labels;
        char text[48];
        for (const int khz : choices()) {
            if (khz == 0) {
                std::snprintf(text, sizeof(text), "Stock (%.1f MHz)",
                              static_cast<double>(Clocks::GetStockRate(domain)) / 1e6);
            } else {
                std::snprintf(text, sizeof(text), "%.1f MHz", khz / 1000.0);
            }
            labels.emplace_back(text);
        }
        return labels;
    };
    entry.selected_option = nearest_index;
    entry.choose_option = [set, choices](int index) {
        const std::vector<int> khz_choices = choices();
        if (index >= 0 && index < static_cast<int>(khz_choices.size())) {
            set(khz_choices[static_cast<std::size_t>(index)]);
        }
    };
    PersistLocal<int>(entry, id, get, set, 0);
    return entry;
}
#endif

template <std::size_t N>
SettingEntry LocalChoice(const char* id, const Meta& meta, std::function<int()> get,
                         std::function<void(int)> set, int fallback,
                         const std::array<const char*, N>& names) {
    SettingEntry entry = Base(meta);
    entry.value = [get, &names] {
        const auto index = static_cast<std::size_t>(get());
        return std::string{index < names.size() ? names[index] : "Unknown"};
    };
    entry.step = [get, set](int dir) {
        set(std::clamp(get() + dir, 0, static_cast<int>(N) - 1));
    };
    PersistLocal<int>(entry, id, get, set, fallback);
    return entry;
}

template <std::size_t N>
SettingEntry ProfileChoice(const Meta& meta, ProfileValue field,
                           const std::array<const char*, N>& names, int lo = 0) {
    SettingEntry entry = Base(meta);
    entry.id = meta.label;
    entry.value = [field, &names, lo] {
        const auto index = static_cast<std::size_t>(GetProfileValue(field) - lo);
        return std::string{index < names.size() ? names[index] : "Unknown"};
    };
    entry.step = [field, lo](int dir) {
        SetProfileValue(field, std::clamp(GetProfileValue(field) + dir, lo,
                                          lo + static_cast<int>(N) - 1));
    };
    return entry;
}

class Table {
public:
    Table(std::vector<SettingEntry>& out, Category category) : out{out}, category{category} {}

    void Group(const char* name) {
        subgroup = name;
    }

    void Ini(const char* name) {
        section = name;
    }

    Table& operator<<(SettingEntry entry) {
        if ((entry.flags & EntryFlag::QuickOnly) == 0) {
            entry.category = category;
        }
        entry.subgroup = subgroup;
        if (entry.IsPersisted()) {
            entry.group = section;
        }
        out.push_back(std::move(entry));
        return *this;
    }

private:
    std::vector<SettingEntry>& out;
    Category category;
    const char* subgroup = "";
    const char* section = "Miscellaneous";
};

SettingEntry Relayout(SettingEntry entry) {
    entry.flags |= EntryFlag::Relayout;
    entry.step = [step = std::move(entry.step)](int dir) {
        step(dir);
        RequestLayoutUpdate();
    };
    return entry;
}

bool StereoIsOff() {
    return Settings::values.render_3d.GetValue() == Settings::StereoRenderOption::Off;
}

SettingEntry WithDefault(SettingEntry entry, const char* text) {
    entry.default_text = [text] { return std::string{text}; };
    return entry;
}

SettingEntry LocalEnum(const char* id, const Meta& meta, std::function<int()> get,
                       std::function<void(int)> set, int fallback, int count,
                       std::function<const char*(int)> name) {
    SettingEntry entry = Base(meta);
    entry.value = [get, name] { return std::string{name(get())}; };
    entry.step = [get, set, count](int dir) { set(std::clamp(get() + dir, 0, count - 1)); };
    PersistLocal<int>(entry, id, get, set, fallback);
    return entry;
}

SettingEntry GraphicsApiEntry() {
    auto& setting = Settings::values.graphics_api;
    SettingEntry entry = Base({"Graphics API"});
    entry.value = [&setting] { return std::string{GraphicsApiName(setting.GetValue())}; };
    entry.step = [&setting](int dir) {
        std::vector<Settings::GraphicsAPI> apis;
        for (const auto api : kGraphicsApis) {
            if (api != Settings::GraphicsAPI::Vulkan || Common::IsVulkanAvailable()) {
                apis.push_back(api);
            }
        }
        const auto it = std::find(apis.begin(), apis.end(), setting.GetValue());
        const int current = it == apis.end() ? 0 : static_cast<int>(it - apis.begin());
        setting = apis[std::clamp(current + dir, 0, static_cast<int>(apis.size()) - 1)];
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry FrameLimitEntry() {
    auto& setting = Settings::values.frame_limit;
    SettingEntry entry = Base({"Frame Limit", "", EntryFlag::None, QuickSection::System});
    entry.value = [&setting] {
        const int limit = static_cast<int>(setting.GetValue());
        return limit == 0 ? std::string{"Off"} : std::to_string(limit) + "%";
    };
    entry.step = [&setting](int dir) {
        setting =
            static_cast<double>(std::clamp(static_cast<int>(setting.GetValue()) + dir * 5, 0, 1000));
    };
    Persist(entry, setting);
    return entry;
}

#ifdef __SWITCH2__
constexpr int MaxResolutionFactor = 10;
#else
constexpr int MaxResolutionFactor = 4;
#endif

SettingEntry ResolutionEntry() {
    auto& setting = Settings::values.resolution_factor;
    SettingEntry entry = Base({"Internal Resolution", "", EntryFlag::None, QuickSection::Graphics});
    entry.value = [&setting] {
        switch (setting.GetValue()) {
        case 0:
            return std::string{"Auto (window)"};
        case 1:
            return std::string{"Native (1x)"};
        default:
            return std::to_string(setting.GetValue()) + "x";
        }
    };
    entry.step = [&setting](int dir) {
        setting = static_cast<u32>(std::clamp(static_cast<int>(setting.GetValue()) + dir, 0, MaxResolutionFactor));
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry RegionEntry() {
    auto& setting = Settings::values.region_value;
    SettingEntry entry = Base({"Console Region"});
    entry.value = [&setting] {
        const auto index = static_cast<std::size_t>(setting.GetValue() + 1);
        return std::string{index < kRegionNames.size() ? kRegionNames[index] : "Auto"};
    };
    entry.step = [&setting](int dir) {
        setting = static_cast<s32>(std::clamp(setting.GetValue() + dir, -1, 6));
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry StereoModeEntry() {
    SettingEntry entry = Choice({"Stereoscopic 3D", "", EntryFlag::None, QuickSection::Stereo},
                                Settings::values.render_3d, kStereoNames);
    entry.step = [step = std::move(entry.step)](int dir) {
        step(dir);
        if (!StereoIsOff()) {
            if (Settings::values.factor_3d.GetValue() == 0) {
                Settings::values.factor_3d = 60;
            }
            Settings::values.disable_right_eye_render = false;
        }
    };
    return Relayout(std::move(entry));
}

SettingEntry StereoDepthEntry() {
    SettingEntry entry = Number({"Stereoscopic Depth", "", EntryFlag::None, QuickSection::Stereo},
                                Settings::values.factor_3d, 0, 100, 5, "%");
    entry.value = [value = std::move(entry.value)] {
        return StereoIsOff() ? std::string{"Needs 3D"} : value();
    };
    entry.step = [step = std::move(entry.step)](int dir) {
        if (!StereoIsOff()) {
            step(dir);
        }
    };
    entry.default_text = [] { return std::string{StereoIsOff() ? "0" : "60"}; };
    return entry;
}

SettingEntry DisableRightEyeEntry() {
    auto& setting = Settings::values.disable_right_eye_render;
    SettingEntry entry = Base({"Disable Right Eye Render",
                               "Skips the top screen's second eye. Much faster in some games, "
                               "flickers/bugs in others.",
                               EntryFlag::None, QuickSection::Stereo});
    entry.value = [&setting] {
        return StereoIsOff() ? BoolText(setting.GetValue()) : std::string{"Required for 3D"};
    };
    entry.step = [&setting](int dir) {
        if (StereoIsOff()) {
            setting = dir > 0;
        }
    };
    entry.boolean = [&setting] { return StereoIsOff() && setting.GetValue(); };
    Persist(entry, setting);
    return entry;
}

SettingEntry LargeScreenProportionEntry() {
    auto& setting = Settings::values.large_screen_proportion;
    SettingEntry entry =
        Base({"Large Screen Proportion", "", EntryFlag::None, QuickSection::Display});
    entry.value = [&setting] {
        char buffer[16];
        std::snprintf(buffer, sizeof(buffer), "%.2fx", setting.GetValue());
        return std::string{buffer};
    };
    entry.step = [&setting](int dir) {
        setting = std::clamp(setting.GetValue() + dir * 0.25f, 1.0f, 16.0f);
    };
    Persist(entry, setting);
    return Relayout(std::move(entry));
}

SettingEntry CpuClockEntry() {
    auto& setting = Settings::values.cpu_clock_percentage;
    SettingEntry entry = Base({"CPU Clock", "Speed the emulated 3DS CPU is ran at", EntryFlag::None,
                               QuickSection::System});
    entry.value = [&setting] { return std::to_string(setting.GetValue()) + "%"; };
    entry.step = [&setting](int dir) {
        setting = std::clamp(setting.GetValue() + dir * 5, 25, 400);
        auto& system = Core::System::GetInstance();
        if (system.IsPoweredOn()) {
            system.CoreTiming().UpdateClockSpeed(static_cast<u32>(setting.GetValue()));
        }
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry AudioStretchingEntry() {
    auto& setting = Settings::values.enable_audio_stretching;
    SettingEntry entry = Base({"Audio Stretching",
                               "Resamples audio to hide dropouts when the emulator runs slow.",
                               EntryFlag::None, QuickSection::Audio});
    const auto get = [&setting] { return setting.GetValue(); };
    entry.value = [get] { return BoolText(get()); };
    entry.step = [&setting](int dir) {
        setting = dir > 0;
        auto& system = Core::System::GetInstance();
        if (system.IsPoweredOn()) {
            system.DSP().EnableStretching(dir > 0);
        }
    };
    entry.boolean = get;
    Persist(entry, setting);
    return entry;
}

#ifdef __SWITCH2__
SettingEntry MicrophoneEntry() {
    using AudioCore::InputType;
    static constexpr std::array types{InputType::Horizon, InputType::Static, InputType::Null};
    static constexpr std::array names{"Console", "Static noise", "None"};

    auto& setting = Settings::values.input_type;
    SettingEntry entry = Base({"Microphone",
                               "What the 3DS microphone hears. Static noise passes for blowing.",
                               EntryFlag::None, QuickSection::Audio});
    const auto index = [&setting] {
        const auto it = std::ranges::find(types, setting.GetValue());
        return it == types.end() ? 0 : static_cast<int>(it - types.begin());
    };
    entry.value = [index] { return std::string{names[index()]}; };
    entry.step = [&setting, index](int dir) {
        setting = types[std::clamp(index() + dir, 0, static_cast<int>(types.size()) - 1)];
        auto& system = Core::System::GetInstance();
        if (system.IsPoweredOn()) {
            Service::MIC::ReloadMic(system);
        }
    };
    Persist(entry, setting);
    return entry;
}
#endif

SettingEntry ClockOffsetEntry() {
    auto& setting = Settings::values.init_time_offset;
    SettingEntry entry = Base({"Clock Offset"});
    entry.value = [&setting] {
        const long long days = setting.GetValue() / 86400;
        return std::to_string(days) + (days == 1 || days == -1 ? " day" : " days");
    };
    entry.step = [&setting](int dir) {
        const long long days =
            std::clamp<long long>(setting.GetValue() / 86400 + dir, -3650, 3650);
        setting = static_cast<s64>(days * 86400);
    };
    Persist(entry, setting);
    return entry;
}

SettingEntry PlayCoinsEntry() {
    SettingEntry entry = Base({"Play Coins"});
    entry.id = "Play Coins";
    entry.value = [] { return std::to_string(GetPlayCoins()); };
    entry.step = [](int dir) { SetPlayCoins(std::clamp(GetPlayCoins() + dir, 0, 300)); };
    return entry;
}

SettingEntry BirthMonthEntry() {
    SettingEntry entry =
        ProfileChoice({"Birthday Month"}, ProfileValue::BirthMonth, kMonthNames, 1);
    entry.step = [step = std::move(entry.step)](int dir) {
        step(dir);
        SetProfileValue(ProfileValue::BirthDay,
                        std::min(GetProfileValue(ProfileValue::BirthDay),
                                 ProfileBirthMonthLength()));
    };
    return entry;
}

SettingEntry BirthDayEntry() {
    SettingEntry entry = Base({"Birthday Day"});
    entry.id = "Birthday Day";
    entry.value = [] { return std::to_string(GetProfileValue(ProfileValue::BirthDay)); };
    entry.step = [](int dir) {
        SetProfileValue(ProfileValue::BirthDay,
                        std::clamp(GetProfileValue(ProfileValue::BirthDay) + dir, 1,
                                   ProfileBirthMonthLength()));
    };
    return entry;
}

SettingEntry SystemSetupEntry() {
    SettingEntry entry = Base({"System Setup Required",
                               "Whether the emulated console still wants its first-boot setup."});
    entry.id = "System Setup Required";
    entry.value = [] { return BoolText(IsSystemSetupNeeded()); };
    entry.step = [](int dir) { SetSystemSetupNeeded(dir > 0); };
    entry.boolean = [] { return IsSystemSetupNeeded(); };
    return entry;
}

SettingEntry UniqueDataEntry(UniqueDataFile file) {
    const auto modal = static_cast<SettingsModal>(static_cast<int>(SettingsModal::InstallSecureInfo) +
                                                  static_cast<int>(file));
    const auto slot = static_cast<std::size_t>(file);
    return Modal({UniqueDataFileName(file)}, modal, [slot] { return s_unique_data_status[slot]; });
}

SettingEntry LayoutCycleEntry() {
    SettingEntry entry = Modal({"R3 Screen Layouts",
                                "Which screen arrangements the R3 button cycles between in game."},
                               SettingsModal::LayoutCycle, [] {
                                   const int total = GetScreenLayoutCount();
                                   const std::uint32_t mask = GetLayoutCycleMask();
                                   int enabled = 0;
                                   for (int i = 0; i < total; ++i) {
                                       enabled += (mask & (1u << i)) != 0 ? 1 : 0;
                                   }
                                   return std::to_string(enabled) + " of " + std::to_string(total);
                               });
    PersistLocal<int>(
        entry, "layout_cycle_mask", [] { return static_cast<int>(GetLayoutCycleMask()); },
        [](int mask) { SetLayoutCycleMask(static_cast<std::uint32_t>(mask)); },
        (1 << GetBuiltinScreenLayoutCount()) - 1);
    return entry;
}

SettingEntry CustomLayoutsEntry() {
    return Modal({"Custom Layouts"}, SettingsModal::CustomLayouts, [] { return std::string{}; });
}

SettingEntry ClearShaderCacheEntry() {
    return Modal({"Clear Shader Cache", "Deletes all cached shaders."},
                 SettingsModal::ClearShaderCache, [] { return FormatSize(s_shader_cache_size); });
}

#ifdef ENABLE_LSFG
SettingEntry FrameGenerationEntry() {
    auto& setting = Settings::values.use_frame_generation;
    SettingEntry entry = Base({"Frame Generation",
                               "Interpolates extra frames between rendered ones to smooth motion.",
                               EntryFlag::None, QuickSection::Graphics});
    const auto get = [&setting] { return setting.GetValue(); };
    entry.value = [get] {
        if (!get()) {
            return BoolText(false);
        }
        const auto decision = VideoCore::GetFrameGenerationDecision();
        std::string text = "On: " + std::string{VideoCore::FrameGenerationStateName(decision.state)};
        if (decision.multiplier != 0) {
            text += " " + std::to_string(decision.multiplier) + "x";
        }
        return text;
    };
    entry.step = [&setting](int dir) { setting = dir > 0; };
    entry.boolean = get;
    Persist(entry, setting);
    return entry;
}

SettingEntry LosslessDllEntry() {
    const bool present = VideoCore::IsLsfgShaderDllPresent();
    SettingEntry entry =
        Base({"Lossless.dll", "Place Lossless.dll under sdmc:/switch/dekopon/lsfg"});
    entry.id = "Lossless.dll";
    entry.value = [present] { return std::string{present ? "Found" : "Missing"}; };
    entry.step = [](int) {};
    return entry;
}
#endif

SettingEntry ScreenLayoutEntry() {
    SettingEntry entry = Base({"Screen Layout", "", EntryFlag::QuickOnly, QuickSection::Display});
    entry.id = "Screen Layout";
    entry.value = [] { return std::string{CurrentScreenLayoutName()}; };
    entry.step = [](int dir) { StepScreenLayout(dir); };
    return entry;
}

SettingEntry LayoutEditorEntry() {
    SettingEntry entry =
        Base({"Layout Editor",
              "Drag and resize the screens on the touchscreen and save them as a custom layout.",
              EntryFlag::QuickOnly, QuickSection::Display});
    entry.id = "Layout Editor";
    entry.value = [] { return std::string{}; };
    entry.step = [](int dir) {
        if (dir >= 0) {
            OpenLayoutEditor();
        }
    };
    return entry;
}

SettingEntry SwapScreensEntry() {
    SettingEntry entry = Base({"Swap Screens", "", EntryFlag::QuickOnly, QuickSection::Display});
    entry.id = "Swap Screens";
    entry.value = [] { return std::string{}; };
    entry.step = [](int) { ToggleSwapScreens(); };
    return entry;
}

SettingEntry PointerModeEntry() {
    SettingEntry entry = Base({"Pointer Mode", "Drives the 3DS touch screen with a stick or gyro.",
                               EntryFlag::QuickOnly, QuickSection::Input});
    entry.id = "Pointer Mode";
    entry.value = [] { return BoolText(IsPointerModeActive()); };
    entry.step = [](int dir) { SetPointerMode(dir > 0); };
    entry.boolean = [] { return IsPointerModeActive(); };
    return entry;
}

SettingEntry GyroSensitivityEntry(bool horizontal) {
    const char* label = horizontal ? "Gyro Sensitivity X" : "Gyro Sensitivity Y";
    const char* id = horizontal ? "gyro_sensitivity_x" : "gyro_sensitivity_y";
    return LocalNumber(
        id, {label, "", EntryFlag::None, QuickSection::Input},
        [horizontal] { return horizontal ? GetGyroSensitivityX() : GetGyroSensitivityY(); },
        [horizontal](int value) {
            SetGyroSensitivity(horizontal ? value : GetGyroSensitivityX(),
                               horizontal ? GetGyroSensitivityY() : value);
        },
        100, 10, 500, 10, "%");
}

void BuildGeneral(std::vector<SettingEntry>& out) {
    Table t{out, Category::General};

    t.Group("Performance");
    t.Ini("Renderer");
    t << FrameLimitEntry();
    t.Ini("Core");
    t << CpuClockEntry();
    t.Ini("Switch");
#ifdef __SWITCH2__
    namespace Clocks = Common::Horizon::Clocks;
    t << ClockEntry("cpu_clock_override",
                    {"CPU Clock", "Speed the Switch 2's own CPU is ran at", EntryFlag::None,
                     QuickSection::System},
                    Clocks::Domain::Cpu);
    t << ClockEntry("gpu_clock_override", {"GPU Clock", "", EntryFlag::None, QuickSection::System},
                    Clocks::Domain::Gpu);
    t << ClockEntry("memory_clock_override",
                    {"Memory Clock", "", EntryFlag::None, QuickSection::System},
                    Clocks::Domain::Memory);
#else
    t << LocalChoice(
        "handheld_clock_profile", {"Handheld Clock Profile"},
        [] { return static_cast<int>(GetClockProfile()); },
        [](int value) { SetClockProfile(static_cast<ClockProfile>(value)); },
        static_cast<int>(ClockProfile::Unchanged), kClockProfileNames);
#endif

    t.Group("On-Screen");
    t.Ini("Renderer");
    t << Toggle({"Show FPS Counter", "", EntryFlag::None, QuickSection::Display},
                Settings::values.show_fps);
    t << Toggle({"Shader Compile Notice", "", EntryFlag::None, QuickSection::Display},
                Settings::values.show_shader_compile_notice);

    t.Group("Quick Menu");
    t.Ini("Switch");
    t << LocalBool("pause_in_menu",
                   {"Pause In Quick Menu", "Freezes the game while the in-game menu is open.",
                    EntryFlag::None, QuickSection::System},
                   IsPauseInQuickMenu, SetPauseInQuickMenu, true);

    t.Group("Library");
    t << LocalBool("download_covers", {"Download Covers"}, AreCoverDownloadsEnabled,
                   SetCoverDownloadsEnabled, true);
    t << LocalBool("animated_banners", {"Animated Banners"}, AreAnimatedBannersEnabled,
                   SetAnimatedBannersEnabled, true);
    t << LocalBool("banner_sound", {"Banner Sound"}, IsBannerSoundEnabled, SetBannerSoundEnabled,
                   true);
    t << LocalBool("menu_snow", {"Falling Snow"}, IsMenuSnowEnabled, SetMenuSnowEnabled,
                   true);

    t.Group("Updates");
    if constexpr (kSelfUpdateSupported) {
        t << LocalChoice(
            "update_channel", {"Update Channel"},
            [] { return static_cast<int>(GetUpdateChannel()); },
            [](int value) { SetUpdateChannel(static_cast<UpdateChannel>(value)); }, 0,
            kUpdateChannelNames);
    }
    t << LocalBool("show_whats_new",
                   {"Show What's New", "Shows the release notes card after an update."},
                   IsWhatsNewCardEnabled, SetWhatsNewCardEnabled, true);
    if constexpr (kSelfUpdateSupported) {
        t << Modal({"Check for Updates"}, SettingsModal::CheckForUpdates,
                   [] { return std::string{CurrentVersion()}; });
    }
    t << Modal({"Release Notes"}, SettingsModal::ReleaseNotes,
               [] { return std::string{CurrentVersion()}; });

    t.Group("Maintenance");
    t << Modal({"Reset All Settings",
                "Returns every setting to a preset. Folders, titles, saves, etc. are untouched."},
               SettingsModal::ResetDefaults, [] { return std::string{}; });
}

void BuildGraphics(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Graphics};
    t.Ini("Renderer");

    t.Group("Backend");
    t << GraphicsApiEntry();
    t << Toggle(
        {"SPIR-V Shader Generation", "Emits SPIR-V directly instead of GLSL."},
        v.spirv_shader_gen);
    t << Toggle({"Disable SPIR-V Optimizer",
                 "Skips the SPIR-V optimiser. Compiles faster, runs (slightly) slower."},
                v.disable_spirv_optimizer);

    t.Group("Shaders");
    t << Toggle({"Hardware Shader",
                 "Runs PICA vertex shaders on the GPU. Turning this off is much slower.",
                 EntryFlag::None, QuickSection::Graphics},
                v.use_hw_shader);
    t << Toggle({"Accurate Shader Multiplication",
                 "Fixes some geometry bugs at the cost of some performance"},
                v.shaders_accurate_mul);
    t << Toggle({"Shader JIT",
                 "Compiles CPU-side PICA shaders to native code instead of interpreting them."},
                v.use_shader_jit);
    t << Toggle({"Async Shader Compilation",
                 "Builds shaders on a background thread. Cuts hitching at the cost of one-time visual bugs."},
                v.async_shader_compilation);
    t << Toggle({"Async Vertex Shader Compilation",
                 "Introduces slight visual artefacts during compilation but runs faster"},
                v.async_vertex_shader_compilation);
    t << Toggle({"Disk Shader Cache",
                 "Keeps compiled shaders on the SD card so later runs hitch less."},
                v.use_disk_shader_cache);
    t << ClearShaderCacheEntry();

    t.Group("Threading");
    t << Toggle({"Async GPU", "Runs the emulated GPU on its own thread"}, v.async_gpu_emulation);
    t << Toggle({"Strict GPU Sync", "Drains the GPU queue after every trigger. For debugging."},
                v.strict_gpu_sync);
    t << Toggle({"Async Presentation", "Hands finished frames to the display from another thread."},
                v.async_presentation);

    t.Group("Presentation");
    t << Toggle({"VSync", "Turn off to let games run faster than the display's refresh rate."},
                v.use_vsync);
    t << Toggle({"Detect Display Refresh Rate",
                 "Reads the panel's real refresh rate instead of assuming 60 Hz."},
                v.use_display_refresh_rate_detection);
    t << Toggle({"Skip Duplicate Frames"}, v.use_skip_duplicate_frames);

#ifdef ENABLE_LSFG
    t.Group("Frame Generation");
    t << FrameGenerationEntry();
    t << LosslessDllEntry();
    t << Number({"Frame Gen Max Multiplier",
                 "Ceiling on frames presented per rendered frame.", EntryFlag::None,
                 QuickSection::Graphics},
                v.frame_generation_multiplier, 2, 4, 1, "x");
#ifndef __SWITCH2__
    t << Toggle({"Frame Gen Above 60 Hz",
                 "Lets frame generation exceed 60 fps. Only useful on an overclocked display."},
                v.frame_generation_high_refresh);
#endif
    t << Toggle({"Frame Gen Performance Mode", "Trades visual quality for better performance"},
                v.frame_generation_performance_mode);
    t << Number({"Frame Gen Flow Scale"}, v.frame_generation_flow_scale, 12, 100, 1, "%");
#endif

    t.Group("Accuracy");
    t << Toggle({"Simulate 3DS GPU Timings"}, v.simulate_3ds_gpu_timings);
    t << Number({"Render Thread Delay"}, v.delay_game_render_thread_us, 0, 10000, 100, " us");
}

void BuildEnhancements(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Enhancements};
    t.Ini("Renderer");

    t.Group("Resolution");
    t << ResolutionEntry();
    t << Relayout(Toggle({"Integer Scaling", "", EntryFlag::None, QuickSection::Graphics},
                         v.use_integer_scaling));

    t.Group("Filtering");
    t << Toggle({"Linear Filtering", "", EntryFlag::None, QuickSection::Graphics}, v.filter_mode);
    t << Choice(
        {"Texture Filter", "Upscales game textures.", EntryFlag::None, QuickSection::Graphics},
        v.texture_filter, kTextureFilterNames);
    t << Choice({"Texture Sampling", "Overrides how the game asked its textures to be sampled.",
                 EntryFlag::None, QuickSection::Graphics},
                v.texture_sampling, kTextureSamplingNames);
    t << WithDefault(Choice({"Anisotropic Filtering", "Sharpens textures viewed at a steep angle.",
                             EntryFlag::None, QuickSection::Graphics},
                            v.anisotropic_filtering, kAnisotropyNames),
                     "0");

    t.Group("Custom Textures");
    t.Ini("Utility");
    t << Toggle({"Custom Textures", "Loads a texture pack from load/textures/<title id>/.",
                 EntryFlag::None, QuickSection::Graphics},
                v.custom_textures);
    t << Toggle({"Preload Custom Textures",
                 "Loads all custom textures at boot. Can cause memory issues but avoids hitching."},
                v.preload_textures);
    t << Toggle({"Async Custom Texture Loading", "Decodes pack textures on background threads."},
                v.async_custom_loading);
}

void BuildStereo3D(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Stereo3D};

    t.Group("Stereoscopic 3D");
    t.Ini("Renderer");
    t << StereoModeEntry();
    t << StereoDepthEntry();
    t << Toggle({"Swap Eyes", "", EntryFlag::None, QuickSection::Stereo}, v.swap_eyes_3d);
    t << Choice({"Eye Rendered In 2D", "", EntryFlag::None, QuickSection::Stereo},
                v.mono_render_option, kMonoEyeNames);
    t << DisableRightEyeEntry();

    t.Group("Nintendo Labo VR");
    t.Ini("Layout");
    t << Relayout(Number({"Labo VR Image Size", "", EntryFlag::None, QuickSection::Stereo},
                         v.cardboard_screen_size, 30, 100, 5, "%"));
    t << Relayout(
        WithDefault(Number({"Labo VR Horizontal Align", "", EntryFlag::None, QuickSection::Stereo},
                           v.cardboard_x_shift, -100, 100, 5, "%"),
                    "35"));
    t << Relayout(Number({"Labo VR Vertical Align", "", EntryFlag::None, QuickSection::Stereo},
                         v.cardboard_y_shift, -100, 100, 5, "%"));
}

void BuildAudio(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Audio};
    t.Ini("Audio");

    t.Group("Output");
    t << Choice({"Audio Emulation", "HLE is more performant while LLE is more accurate."},
                v.audio_emulation, kAudioEmulationNames);
    t << Percent({"Volume", "", EntryFlag::None, QuickSection::Audio}, v.volume, 0, 100, 5);
    t << Toggle({"Simulate Headphones", "", EntryFlag::None, QuickSection::Audio},
                v.simulate_headphones_plugged);

#ifdef __SWITCH2__
    t.Group("Input");
    t << MicrophoneEntry();
#endif

    t.Group("Timing");
    t << AudioStretchingEntry();
    t << Toggle({"Realtime Audio", "Runs the audio mixer at a higher thread priority."},
                v.enable_realtime_audio);
}

void BuildLayout(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Layout};

    t.Group("Screens");
    t << ScreenLayoutEntry();
    t << LayoutEditorEntry();
    t << CustomLayoutsEntry();
    t << SwapScreensEntry();
    t.Ini("Layout");
    t << Relayout(Number({"Screen Gap", "", EntryFlag::None, QuickSection::Display}, v.screen_gap,
                         0, 200, 4, " px"));
    t << LargeScreenProportionEntry();
    t << Relayout(Toggle({"Rotated Stack Equal Width",
                          "Sets the size of both screens equal in vertical orientations.",
                          EntryFlag::None, QuickSection::Display},
                         v.upright_equal_width));
    t.Ini("Switch");
    t << LocalBool("stretch_fullscreen",
                   {"Stretch Fullscreen", "", EntryFlag::None, QuickSection::Display},
                   IsFullscreenStretchEnabled, SetFullscreenStretchEnabled, false);

    t.Group("Screen Overlay");
    t.Ini("Layout");
    t << Relayout(Choice({"Overlay Screen Position", "", EntryFlag::None, QuickSection::Display},
                         v.overlay_screen_position, kOverlayPositionNames));
    t << Relayout(Number({"Overlay Screen Size", "", EntryFlag::None, QuickSection::Display},
                         v.overlay_screen_size, 10, 60, 5, "%"));
    t << Relayout(Number({"Overlay Screen Opacity", "", EntryFlag::None, QuickSection::Display},
                         v.overlay_screen_opacity, 10, 100, 10, "%"));

    t.Group("Padding");
    t << Relayout(
        Number({"Top Screen Padding X"}, v.screen_top_leftright_padding, 0, 200, 4, " px"));
    t << Relayout(
        Number({"Top Screen Padding Y"}, v.screen_top_topbottom_padding, 0, 200, 4, " px"));
    t << Relayout(
        Number({"Bottom Screen Padding X"}, v.screen_bottom_leftright_padding, 0, 200, 4, " px"));
    t << Relayout(
        Number({"Bottom Screen Padding Y"}, v.screen_bottom_topbottom_padding, 0, 200, 4, " px"));

    t.Group("Background");
    t << ColorChannel({"Background Red"}, v.bg_red);
    t << ColorChannel({"Background Green"}, v.bg_green);
    t << ColorChannel({"Background Blue"}, v.bg_blue);

    t.Group("Menu");
    t.Ini("Switch");
    t << LocalNumber(
        "menu_rotation",
        {"Menu Rotation", "Turns the launcher and the in-game overlay on their side.",
         EntryFlag::None, QuickSection::Display},
        GetMenuRotation, SetMenuRotation, 0, 0, 270, 90, " deg");
    t << LocalNumber("menu_depth",
                     {"Menu Depth",
                      "How far the launcher pops out of the screen in 3D modes. Negative sinks "
                      "in to the screen, positive pops out.",
                      EntryFlag::None, QuickSection::Display},
                     GetMenuDepth, SetMenuDepth, 4, -20, 20, 1, " px");
    t << LocalBool("menu_rotate_input",
                   {"Rotate Menu Input",
                    "Turns the d-pad with the menu, for holding the console sideways.",
                    EntryFlag::None, QuickSection::Display},
                   IsMenuInputRotated, SetMenuInputRotated, false);
    t << LayoutCycleEntry();
}

void BuildControls(std::vector<SettingEntry>& out) {
    Table t{out, Category::Controls};
    t.Ini("Controls");

    t.Group("Buttons");
    t << Modal({"Controller Mapping"}, SettingsModal::ControllerMap, [] { return std::string{}; });
    t << Toggle({"Use Artic Base Controller",
                 "Takes input from the real 3DS while connected over Artic Base."},
                Settings::values.use_artic_base_controller);

    t.Group("Touch Pointer");
    t.Ini("Switch");
    t << PointerModeEntry();
    t << LocalEnum(
        "pointer_source", {"Touch Pointer Source", "", EntryFlag::None, QuickSection::Input},
        [] { return static_cast<int>(GetPointerSource()); },
        [](int value) { SetPointerSource(static_cast<PointerSource>(value)); }, 0,
        NumPointerSources,
        [](int value) { return PointerSourceName(static_cast<PointerSource>(value)); });

    t.Group("Motion");
    t << LocalEnum(
        "gyro_source", {"Gyro Source", "", EntryFlag::None, QuickSection::Input},
        [] { return static_cast<int>(GetGyroSource()); },
        [](int value) { SetGyroSource(static_cast<GyroSource>(value)); }, 0, NumGyroSources,
        [](int value) { return GyroSourceName(static_cast<GyroSource>(value)); });
    t << LocalEnum(
        "gyro_orientation", {"Gyro Orientation", "", EntryFlag::None, QuickSection::Input},
        [] { return static_cast<int>(GetGyroOrientation()); },
        [](int value) { SetGyroOrientation(static_cast<GyroOrientation>(value)); }, 0,
        NumGyroOrientations,
        [](int value) { return GyroOrientationName(static_cast<GyroOrientation>(value)); });
    t << GyroSensitivityEntry(true);
    t << GyroSensitivityEntry(false);
}

void BuildSystem(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::System};

    t.Group("Console");
    t.Ini("Core");
    t << WithDefault(
        Toggle({"New 3DS Mode", "Emulates a New 3DS with extra RAM and 4 CPU cores."},
               v.is_new_3ds),
        "false");
    t.Ini("System");
    t << RegionEntry();
    t << Toggle({"Region Free Patch"}, v.apply_region_free_patch);

    t.Group("Profile");
    t << Modal({"Username"}, SettingsModal::Username, [] {
        const std::string name = GetProfileUsername();
        return name.empty() ? std::string{"Not set"} : name;
    });
    t << BirthMonthEntry();
    t << BirthDayEntry();
    t << ProfileChoice({"System Language"}, ProfileValue::Language, kLanguageNames);
    t << Modal({"Country"}, SettingsModal::Country, [] {
        const std::string name{ProfileCountryName()};
        return IsCountryValidForRegion(GetProfileCountry()) ? name : name + " (wrong region)";
    });
    t << ProfileChoice({"Sound Output"}, ProfileValue::SoundMode, kSoundOutputNames);
    t << PlayCoinsEntry();
    t << SystemSetupEntry();

    t.Group("Clock");
    t << Choice({"Clock Source"}, v.init_clock, kInitClockNames);
    t << PersistedModal({"Fixed Clock Time"}, SettingsModal::FixedClock, v.init_time,
                        GetFixedClockText);
    t << ClockOffsetEntry();
    t << Choice({"Initial Ticks"}, v.init_ticks_type, kInitTicksNames);
    t << PersistedModal({"Initial Ticks Value"}, SettingsModal::InitTicksValue,
                        v.init_ticks_override, GetInitTicksText);

    t.Group("Modules");
    t << Toggle({"LLE Applets", "Runs the console's own applets instead of the built-in ones."},
                v.lle_applets);
    t << Toggle(
        {"Required Online LLE Modules", "Loads the real sysmodules some online games insist on."},
        v.enable_required_online_lle_modules);

    t.Group("Plugins");
    t << Toggle({"Plugin Loader", "Loads 3GX plugins for the running game."},
                v.plugin_loader_enabled);
    t << Toggle({"Allow Games To Change Plugin Loader"}, v.allow_plugin_loader);

    t.Group("Pedometer");
    t << Number({"Pedometer Steps Per Hour"}, v.steps_per_hour, 0, 10000, 100);
}

void BuildConsole(std::vector<SettingEntry>& out) {
    Table t{out, Category::Console};
    t.Ini("Debugging");

    t.Group("Identity");
    t << Modal({"Console ID"}, SettingsModal::ConsoleId, GetConsoleIdText);
    t << Modal({"MAC Address"}, SettingsModal::MacAddress, GetMacAddressText);
    t << Toggle({"Unique Data Console Type"}, Settings::values.toggle_unique_data_console_type);

    t.Group("Unique Data");
    t << UniqueDataEntry(UniqueDataFile::SecureInfo);
    t << UniqueDataEntry(UniqueDataFile::FriendCodeSeed);
    t << UniqueDataEntry(UniqueDataFile::Otp);
    t << UniqueDataEntry(UniqueDataFile::Movable);
    t << Modal({"Unlink Console"}, SettingsModal::UnlinkConsole,
               [] { return std::string{IsConsoleLinked() ? "Linked" : "Not linked"}; });
}

void BuildStorage(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Storage};
    t.Ini("Data Storage");

    t.Group("SD Card");
    t << Toggle({"Virtual SD Card"}, v.use_virtual_sd);
    t << Toggle({"Async Filesystem Operations",
                 "Runs guest file reads and writes off the emulated CPU thread."},
                v.async_fs_operations);

    t.Group("Installs");
    t << Toggle({"Compress CIA Installs", "Shrinks installed titles on disk at some CPU cost."},
                v.compress_cia_installs);
}

void BuildAdvanced(std::vector<SettingEntry>& out) {
    auto& v = Settings::values;
    Table t{out, Category::Advanced};

    t.Group("CPU");
    t.Ini("Core");
    t << Toggle(
        {"CPU JIT", "Recompiles ARM11 code rather than running it through the interpreter."},
        v.use_cpu_jit);
    t << Toggle({"Fastmem", "Maps guest memory straight into the JIT's address space."}, v.fastmem);

    t.Group("Speed Hacks");
    t.Ini("Experimental");
    t << LocalBool("movie_cpu_throttle",
                   {"Movie CPU Throttle", "Drops the emulated clock while a cutscene is playing."},
                   IsMovieThrottleEnabled, SetMovieThrottleEnabled, false);
    t << LocalNumber(
        "movie_cpu_clock_percentage", {"Movie CPU Clock"},
        [] { return static_cast<int>(GetMovieThrottleClockPercentage()); },
        [](int value) { SetMovieThrottleClockPercentage(static_cast<std::int32_t>(value)); }, 45,
        10, 100, 5, "%");
    t << Toggle({"Skip Slow Draw", "Drops draws that cannot take the accelerated vertex path."},
                v.skip_slow_draw);
    t << Toggle({"Skip Texture Copy", "Drops texture copies whose source the GPU has not cached."},
                v.skip_texture_copy);
    t << Toggle({"Skip CPU Write", "Keeps cached GPU surfaces through tiny CPU writes."},
                v.skip_cpu_write);

    t.Group("Debug");
    t.Ini("Debugging");
    t << Toggle({"Deterministic Async Operations"}, v.deterministic_async_operations);
    t << Toggle({"Delay Start For LLE Modules"}, v.delay_start_for_lle_modules);
    t << Toggle({"Log Memory Exceptions"}, v.enable_exception_handler);
    t << Toggle({"Renderer Debug"}, v.renderer_debug);
    t << Toggle({"Dump Command Buffers"}, v.dump_command_buffers);

    t.Group("Logging");
    t << Toggle({"Instant Debug Log"}, v.instant_debug_log);
    t.Ini("Miscellaneous");
    t << PersistedModal({"Log Filter"}, SettingsModal::LogFilter, v.log_filter,
                        [] { return Settings::values.log_filter.GetValue(); });
}

std::vector<SettingEntry> BuildRegistry() {
    std::vector<SettingEntry> entries;
    entries.reserve(160);
    BuildGeneral(entries);
    BuildGraphics(entries);
    BuildEnhancements(entries);
    BuildStereo3D(entries);
    BuildAudio(entries);
    BuildLayout(entries);
    BuildControls(entries);
    BuildSystem(entries);
    BuildConsole(entries);
    BuildStorage(entries);
    BuildAdvanced(entries);
    return entries;
}

std::string ToLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char c : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

} // namespace

const char* CategoryName(Category category) {
    switch (category) {
    case Category::General:
        return "General";
    case Category::Graphics:
        return "Graphics";
    case Category::Enhancements:
        return "Enhancements";
    case Category::Stereo3D:
        return "3D";
    case Category::Audio:
        return "Audio";
    case Category::Layout:
        return "Layout";
    case Category::Controls:
        return "Controls";
    case Category::System:
        return "System";
    case Category::Console:
        return "Console";
    case Category::Storage:
        return "Storage";
    case Category::Advanced:
        return "Advanced";
    default:
        return "";
    }
}

const char* QuickSectionName(QuickSection section) {
    switch (section) {
    case QuickSection::Display:
        return "Display";
    case QuickSection::Graphics:
        return "Graphics";
    case QuickSection::Stereo:
        return "3D";
    case QuickSection::Audio:
        return "Audio";
    case QuickSection::Input:
        return "Input";
    case QuickSection::System:
        return "System";
    default:
        return "";
    }
}

const std::vector<SettingEntry>& Registry() {
    static const std::vector<SettingEntry> entries = BuildRegistry();
    return entries;
}

std::vector<const SettingEntry*> EntriesIn(Category category) {
    std::vector<const SettingEntry*> out;
    for (const SettingEntry& entry : Registry()) {
        if (entry.category == category) {
            out.push_back(&entry);
        }
    }
    return out;
}

std::vector<const SettingEntry*> EntriesInQuick(QuickSection section) {
    std::vector<const SettingEntry*> out;
    for (const SettingEntry& entry : Registry()) {
        if (entry.quick == section && entry.IsShownInQuickMenu()) {
            out.push_back(&entry);
        }
    }
    return out;
}

std::vector<const SettingEntry*> SearchEntries(std::string_view query) {
    std::vector<std::string> terms;
    std::istringstream stream{ToLower(query)};
    for (std::string term; stream >> term;) {
        terms.push_back(term);
    }
    if (terms.empty()) {
        return {};
    }

    std::vector<std::pair<int, const SettingEntry*>> ranked;
    for (const SettingEntry& entry : Registry()) {
        const std::string label = ToLower(entry.label);
        const std::string context =
            ToLower(entry.subgroup) + ' ' + ToLower(CategoryName(entry.category));
        const std::string id = ToLower(entry.id != nullptr ? entry.id : "");
        int rank = 0;
        bool matched = true;
        for (const std::string& term : terms) {
            if (label.find(term) != std::string::npos) {
                continue;
            }
            if (context.find(term) != std::string::npos) {
                rank = std::max(rank, 1);
                continue;
            }
            if (id.find(term) != std::string::npos) {
                rank = std::max(rank, 2);
                continue;
            }
            matched = false;
            break;
        }
        if (matched) {
            ranked.push_back({rank, &entry});
        }
    }

    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });

    std::vector<const SettingEntry*> out;
    out.reserve(ranked.size());
    for (const auto& [rank, entry] : ranked) {
        out.push_back(entry);
    }
    return out;
}

std::vector<const SettingEntry*> OverridableEntriesIn(Category category) {
    std::vector<const SettingEntry*> out;
    for (const SettingEntry* entry : EntriesIn(category)) {
        if (entry->IsOverridable()) {
            out.push_back(entry);
        }
    }
    return out;
}

std::vector<const SettingEntry*> SearchOverridableEntries(std::string_view query) {
    std::vector<const SettingEntry*> out;
    for (const SettingEntry* entry : SearchEntries(query)) {
        if (entry->IsOverridable()) {
            out.push_back(entry);
        }
    }
    return out;
}

bool CategoryHasOverridables(Category category) {
    for (const SettingEntry& entry : Registry()) {
        if (entry.category == category && entry.IsOverridable()) {
            return true;
        }
    }
    return false;
}

void RestoreGlobalSettings() {
    for (const SettingEntry& entry : Registry()) {
        if (entry.set_global) {
            entry.set_global(true);
        }
    }
}

const SettingEntry* FindEntry(std::string_view id) {
    for (const SettingEntry& entry : Registry()) {
        if (entry.id != nullptr && id == entry.id) {
            return &entry;
        }
    }
    return nullptr;
}

void ResetEntriesToDefaults() {
    for (const SettingEntry& entry : Registry()) {
        if (entry.IsPersisted()) {
            entry.load(entry.default_text());
        }
    }
}

const char* ActiveGraphicsBackendName() {
    return GraphicsApiName(Settings::GetWorkingGraphicsAPI());
}

void RefreshShaderCacheSize() {
    s_shader_cache_size = GetShaderCacheSize();
}

void RefreshUniqueDataStatus() {
    for (std::size_t i = 0; i < s_unique_data_status.size(); ++i) {
        s_unique_data_status[i] = UniqueDataStatus(static_cast<UniqueDataFile>(i));
    }
}

} // namespace SwitchFrontend
