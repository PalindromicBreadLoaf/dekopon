// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#ifdef __SWITCH2__

#include <cstdint>
#include <string>
#include <vector>

namespace Common::Horizon::Clocks {

enum class Domain {
    Cpu,
    Gpu,
    Memory,
    Count,
};

inline constexpr std::uint32_t MinCpuOverrideHz = 599'950'000;

void CaptureStockClocks(const std::string& stock_file);

std::vector<std::uint32_t> GetRates(Domain domain);

// 0 is stock
void SetOverride(Domain domain, std::uint32_t hz);
std::uint32_t GetOverride(Domain domain);
std::uint32_t GetStockRate(Domain domain);

void Maintain();

void Shutdown();

} // namespace Common::Horizon::Clocks

#endif
