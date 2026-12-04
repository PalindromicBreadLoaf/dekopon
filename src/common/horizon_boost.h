// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>

namespace Common::Horizon {

// Handheld-mode apm performance configuration.
void ApplyPerformanceConfiguration(std::uint32_t configuration);
void RestorePerformanceConfiguration();

// Raises the CPU clock (and drops the GPU clock) for the duration of the scope.
class CpuBoostScope {
public:
    CpuBoostScope();
    ~CpuBoostScope();

    CpuBoostScope(const CpuBoostScope&) = delete;
    CpuBoostScope& operator=(const CpuBoostScope&) = delete;
};

} // namespace Common::Horizon
