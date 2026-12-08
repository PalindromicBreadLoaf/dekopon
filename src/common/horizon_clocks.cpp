// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/horizon_clocks.h"

#ifdef __SWITCH2__

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>

#include <switch.h>

namespace Common::Horizon::Clocks {

namespace {

constexpr std::uint64_t MaintainIntervalNs = 1'000'000'000;
constexpr std::uint32_t RangeStepHz = 100'000'000;
constexpr std::size_t MaxRates = 128;

constexpr std::size_t DomainCount = static_cast<std::size_t>(Domain::Count);
constexpr std::array<PcvModuleId, DomainCount> ModuleIds{PcvModuleId_CpuBus, PcvModuleId_GPU,
                                                         PcvModuleId_EMC};
constexpr std::array<const char*, DomainCount> DomainNames{"CPU", "GPU", "memory"};

struct DomainState {
    ClkrstSession session{};
    bool open = false;
    std::optional<std::vector<std::uint32_t>> rates;
    std::uint32_t override_hz = 0;
    std::uint32_t applied_hz = 0;
    std::optional<std::uint32_t> stock_hz;
};

std::mutex s_mutex;
std::array<DomainState, DomainCount> s_domains;
bool s_clkrst_ready = false;
bool s_clkrst_failed = false;
std::uint64_t s_last_maintain_ns = 0;
std::string s_stock_file;
AppletHookCookie s_hook_cookie{};
bool s_hooked = false;
bool s_suspended = false;

DomainState* OpenDomain(Domain domain) {
    if (!s_clkrst_ready) {
        if (s_clkrst_failed) {
            return nullptr;
        }
        if (R_FAILED(clkrstInitialize())) {
            s_clkrst_failed = true;
            return nullptr;
        }
        s_clkrst_ready = true;
    }

    const auto index = static_cast<std::size_t>(domain);
    DomainState& state = s_domains[index];
    if (!state.open) {
        if (R_FAILED(clkrstOpenSession(&state.session, ModuleIds[index], 3))) {
            std::fprintf(stderr, "clkrstOpenSession(%s) failed\n", DomainNames[index]);
            return nullptr;
        }
        state.open = true;
    }
    return &state;
}

std::optional<std::uint32_t> ReadRate(DomainState& state) {
    u32 hz = 0;
    if (R_FAILED(clkrstGetClockRate(&state.session, &hz))) {
        return std::nullopt;
    }
    return hz;
}

bool WriteRate(Domain domain, DomainState& state, std::uint32_t hz) {
    if (R_FAILED(clkrstSetClockRate(&state.session, hz))) {
        std::fprintf(stderr, "clkrstSetClockRate(%s, %u) failed\n",
                     DomainNames[static_cast<std::size_t>(domain)], hz);
        return false;
    }
    return true;
}

void UpdateStockFile() {
    if (s_stock_file.empty()) {
        return;
    }

    const bool any_override = std::ranges::any_of(
        s_domains, [](const DomainState& state) { return state.override_hz != 0; });
    if (!any_override) {
        std::remove(s_stock_file.c_str());
        return;
    }

    std::ofstream file{s_stock_file, std::ios::trunc};
    for (const DomainState& state : s_domains) {
        file << state.stock_hz.value_or(0) << '\n';
    }
}

void RestoreStockRate(Domain domain, DomainState& state) {
    if (state.stock_hz) {
        WriteRate(domain, state, *state.stock_hz);
    }
}

void ApplyOverride(Domain domain, DomainState& state) {
    if (WriteRate(domain, state, state.override_hz)) {
        state.applied_hz = ReadRate(state).value_or(state.override_hz);
    }
}

bool ResetByHorizon(DomainState& state) {
    const std::optional<std::uint32_t> current = ReadRate(state);
    if (!current || state.applied_hz == 0 || *current == state.applied_hz) {
        return false;
    }
    state.stock_hz = current;
    return true;
}

void RemoveOverride(Domain domain, DomainState& state) {
    if (state.applied_hz != 0 && !ResetByHorizon(state)) {
        RestoreStockRate(domain, state);
    }
    state.applied_hz = 0;
}

void SetSuspended(bool suspended) {
    std::lock_guard lock{s_mutex};
    if (suspended == s_suspended) {
        return;
    }
    s_suspended = suspended;
    for (std::size_t i = 0; i < DomainCount; ++i) {
        DomainState& state = s_domains[i];
        if (!state.open || state.override_hz == 0) {
            continue;
        }
        if (suspended) {
            RemoveOverride(static_cast<Domain>(i), state);
        } else {
            state.stock_hz = ReadRate(state);
            ApplyOverride(static_cast<Domain>(i), state);
        }
    }
    UpdateStockFile();
}

void OnAppletHook(AppletHookType type, void*) {
    if (type == AppletHookType_OnFocusState) {
        SetSuspended(appletGetFocusState() != AppletFocusState_InFocus);
    } else if (type == AppletHookType_OnExitRequest) {
        SetSuspended(true);
    }
}

} // namespace

void CaptureStockClocks(const std::string& stock_file) {
    std::lock_guard lock{s_mutex};
    s_stock_file = stock_file;
    if (!s_hooked) {
        appletHook(&s_hook_cookie, OnAppletHook, nullptr);
        s_hooked = true;
    }

    std::array<std::uint32_t, DomainCount> saved{};
    bool leftover = false;
    if (std::ifstream file{stock_file}; file) {
        leftover = true;
        for (std::size_t i = 0; i < DomainCount && (file >> saved[i]); ++i) {
        }
    }

    for (std::size_t i = 0; i < DomainCount; ++i) {
        const auto domain = static_cast<Domain>(i);
        DomainState* const state = OpenDomain(domain);
        if (!state) {
            continue;
        }

        if (saved[i] != 0) {
            state->stock_hz = saved[i];
            RestoreStockRate(domain, *state);
        } else {
            state->stock_hz = ReadRate(*state);
        }
    }

    if (leftover) {
        std::remove(stock_file.c_str());
    }
}

std::vector<std::uint32_t> GetRates(Domain domain) {
    std::lock_guard lock{s_mutex};
    DomainState* const state = OpenDomain(domain);
    if (!state) {
        return {};
    }
    if (state->rates) {
        return *state->rates;
    }

    std::vector<std::uint32_t> rates(MaxRates);
    PcvClockRatesListType type = PcvClockRatesListType_Invalid;
    s32 count = 0;
    if (R_FAILED(clkrstGetPossibleClockRates(&state->session, rates.data(),
                                             static_cast<s32>(rates.size()), &type, &count)) ||
        count <= 0) {
        state->rates.emplace();
        return {};
    }
    rates.resize(std::min<std::size_t>(static_cast<std::size_t>(count), MaxRates));

    if (type == PcvClockRatesListType_Range && rates.size() == 2 && rates[1] > rates[0]) {
        const std::uint32_t min_hz = rates[0];
        const std::uint32_t max_hz = rates[1];
        rates.clear();
        for (std::uint64_t hz = min_hz; hz < max_hz && rates.size() < MaxRates - 1;
             hz += RangeStepHz) {
            rates.push_back(static_cast<std::uint32_t>(hz));
        }
        rates.push_back(max_hz);
    }

    state->rates = rates;
    return rates;
}

void SetOverride(Domain domain, std::uint32_t hz) {
    if (domain == Domain::Cpu && hz != 0 && hz < MinCpuOverrideHz) {
        hz = 0;
    }

    std::lock_guard lock{s_mutex};
    DomainState& current = s_domains[static_cast<std::size_t>(domain)];
    if (hz == 0 && current.override_hz == 0) {
        return;
    }

    DomainState* const state = OpenDomain(domain);
    if (!state) {
        return;
    }

    if (hz == 0) {
        RemoveOverride(domain, *state);
        state->override_hz = 0;
        UpdateStockFile();
        return;
    }

    if (state->override_hz == 0) {
        state->stock_hz = ReadRate(*state);
    }
    if (!state->stock_hz) {
        return;
    }

    state->override_hz = hz;
    UpdateStockFile();
    ApplyOverride(domain, *state);
}

std::uint32_t GetOverride(Domain domain) {
    std::lock_guard lock{s_mutex};
    return s_domains[static_cast<std::size_t>(domain)].override_hz;
}

std::uint32_t GetStockRate(Domain domain) {
    std::lock_guard lock{s_mutex};
    return s_domains[static_cast<std::size_t>(domain)].stock_hz.value_or(0);
}

void Maintain() {
    std::lock_guard lock{s_mutex};
    if (s_suspended) {
        return;
    }
    const std::uint64_t now = armTicksToNs(armGetSystemTick());
    if (s_last_maintain_ns != 0 && now - s_last_maintain_ns < MaintainIntervalNs) {
        return;
    }
    s_last_maintain_ns = now;

    for (std::size_t i = 0; i < DomainCount; ++i) {
        DomainState& state = s_domains[i];
        if (!state.open || state.override_hz == 0) {
            continue;
        }
        if (ResetByHorizon(state)) {
            ApplyOverride(static_cast<Domain>(i), state);
            UpdateStockFile();
        }
    }
}

void Shutdown() {
    for (std::size_t i = 0; i < DomainCount; ++i) {
        SetOverride(static_cast<Domain>(i), 0);
    }

    std::lock_guard lock{s_mutex};
    if (s_hooked) {
        appletUnhook(&s_hook_cookie);
        s_hooked = false;
    }
    for (DomainState& state : s_domains) {
        if (state.open) {
            clkrstCloseSession(&state.session);
        }
        state.open = false;
    }
    if (s_clkrst_ready) {
        clkrstExit();
        s_clkrst_ready = false;
    }
}

} // namespace Common::Horizon::Clocks

#endif
