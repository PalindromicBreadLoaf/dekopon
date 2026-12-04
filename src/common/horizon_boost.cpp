// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/horizon_boost.h"

#ifdef __SWITCH__
#include <atomic>
#include <mutex>
#include <optional>

#include <switch.h>
#endif

namespace Common::Horizon {

#ifdef __SWITCH__

namespace {
std::atomic<int> s_boost_depth{0};

std::mutex s_apm_mutex;
bool s_apm_ready = false;
std::optional<std::uint32_t> s_original_configuration;

bool EnsureApm() {
    if (appletGetAppletType() != AppletType_Application) {
        return false;
    }
    if (!s_apm_ready) {
        s_apm_ready = R_SUCCEEDED(apmInitialize());
    }
    return s_apm_ready;
}
} // namespace

void ApplyPerformanceConfiguration(std::uint32_t configuration) {
    std::lock_guard lock{s_apm_mutex};
    if (!EnsureApm()) {
        return;
    }
    if (!s_original_configuration) {
        std::uint32_t original = 0;
        s_original_configuration =
            R_SUCCEEDED(apmGetPerformanceConfiguration(ApmPerformanceMode_Normal, &original))
                ? original
                : 0;
    }
    apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, configuration);
}

void RestorePerformanceConfiguration() {
    std::lock_guard lock{s_apm_mutex};
    if (!s_apm_ready) {
        return;
    }
    if (s_original_configuration.value_or(0) != 0) {
        apmSetPerformanceConfiguration(ApmPerformanceMode_Normal, *s_original_configuration);
    }
    s_original_configuration.reset();
}

CpuBoostScope::CpuBoostScope() {
    if (s_boost_depth.fetch_add(1) == 0) {
        appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    }
}

CpuBoostScope::~CpuBoostScope() {
    if (s_boost_depth.fetch_sub(1) == 1) {
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    }
}

#else

void ApplyPerformanceConfiguration(std::uint32_t) {}
void RestorePerformanceConfiguration() {}

CpuBoostScope::CpuBoostScope() = default;
CpuBoostScope::~CpuBoostScope() = default;

#endif

} // namespace Common::Horizon
