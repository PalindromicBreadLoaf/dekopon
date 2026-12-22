// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "citra_switch/module_check.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "common/vulkan_module.h"

#ifndef __SWITCH2__
#include <sys/stat.h>
#include <uamrt_dnro.h>
#endif

namespace SwitchFrontend {

namespace {

void AddError(ModuleCheck& check, const std::string& text) {
    LOG_ERROR(Frontend, "{}", text);
    if (!check.error.empty()) {
        check.error += "\n\n";
    }
    check.error += text;
}

} // namespace

ModuleCheck CheckRuntimeModules() {
    ModuleCheck check;

#ifndef __SWITCH2__
    if (uamrt_dnro_load(nullptr) != 0) {
        struct stat st;
        const bool exists = stat("sdmc:/lib/uamrt.dnro", &st) == 0;
        AddError(check, exists ? "sdmc:/lib/uamrt.dnro could not be loaded. Please update libuamrt."
                               : "sdmc:/lib/uamrt.dnro is missing. The deko3d backend requires libuamrt "
                                 "to function. Please install libuamrt.");
        check.can_run_games = Settings::GetWorkingGraphicsAPI() == Settings::GraphicsAPI::Vulkan;
    }
#endif

#ifdef ENABLE_VULKAN
    if (Settings::values.graphics_api.GetValue() == Settings::GraphicsAPI::Vulkan &&
        !Common::IsVulkanAvailable()) {
        AddError(check, std::string{Common::VulkanModulePath} +
                            " is missing, so the Vulkan backend is unavailable. "
                            "Please either nstall it or change the graphics backend setting.");
    }
#endif

    return check;
}

} // namespace SwitchFrontend
