// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#if defined(__SWITCH__) && defined(ENABLE_VULKAN)
#include <string>
#include <sys/stat.h>
#endif

#ifdef __SWITCH2__
extern "C" char** __system_argv;
#endif

namespace Common {

#ifdef __SWITCH2__
inline constexpr char VulkanModulePath[] = "sdmc:/kaihen/lib/libouncevk.so.1";
#else
inline constexpr char VulkanModulePath[] = "sdmc:/lib/nvk.dnro";
#endif

// Vulkan is only available if the module is present
inline bool IsVulkanAvailable() {
#ifdef __SWITCH__
#ifdef ENABLE_VULKAN
    static const bool available = [] {
        struct stat st;
        if (stat(VulkanModulePath, &st) == 0) {
            return true;
        }
#ifdef __SWITCH2__
        if (__system_argv && __system_argv[0]) {
            const std::string nro = __system_argv[0];
            const std::string path = nro.substr(0, nro.rfind('/') + 1) + "libouncevk.so.1";
            return stat(path.c_str(), &st) == 0;
        }
#endif
        return false;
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
