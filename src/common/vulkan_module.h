// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#if defined(__SWITCH__) && !defined(__SWITCH2__) && defined(ENABLE_VULKAN)
#include <sys/stat.h>
#endif

namespace Common {

// Vulkan is only available if the module is present
inline bool IsVulkanAvailable() {
#if defined(__SWITCH__) && !defined(__SWITCH2__)
#ifdef ENABLE_VULKAN
    static const bool available = [] {
        struct stat st;
        return stat("sdmc:/lib/nvk.dnro", &st) == 0;
    }();
    return available;
#else
    return false;
#endif
#else
    return true;
#endif
}

} // namespace Common
