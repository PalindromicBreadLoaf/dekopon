// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include "common/horizon_display.h"

#ifdef __SWITCH__
#include <atomic>
#include <switch.h>
#endif

namespace Common::Horizon {

#ifdef __SWITCH__

bool IsDocked() {
    return appletGetOperationMode() == AppletOperationMode_Console;
}

OutputSize GetOutputSize() {
#ifdef __SWITCH2__
    if (!IsDocked()) {
        return {1920, 1080};
    }
    static std::atomic<std::uint64_t> cached{};
    static std::atomic<std::uint64_t> queried_at{};
    const std::uint64_t now = armTicksToNs(armGetSystemTick());
    std::uint64_t packed = cached.load(std::memory_order_relaxed);
    if (packed == 0 || now - queried_at.load(std::memory_order_relaxed) > 500'000'000) {
        s32 width = 0;
        s32 height = 0;
        if (R_FAILED(appletGetDefaultDisplayResolution(&width, &height)) || width <= 0 ||
            height <= 0) {
            width = 1920;
            height = 1080;
        }
        packed = (static_cast<std::uint64_t>(width) << 32) | static_cast<std::uint32_t>(height);
        cached.store(packed, std::memory_order_relaxed);
        queried_at.store(now, std::memory_order_relaxed);
    }
    return {static_cast<std::uint32_t>(packed >> 32), static_cast<std::uint32_t>(packed)};
#else
    if (IsDocked()) {
        return {1920, 1080};
    }
    return {1280, 720};
#endif
}

void ReleaseDisplayLayer(void* native_window) {
#ifdef __SWITCH2__
    nwindowReleaseVi2Layer(static_cast<NWindow*>(native_window));
#else
    (void)native_window;
#endif
}

bool SetNativeWindowSize(void* native_window, std::uint32_t width, std::uint32_t height) {
    NWindow* window = static_cast<NWindow*>(native_window);
    if (window == nullptr || !nwindowIsValid(window)) {
        return false;
    }
    return R_SUCCEEDED(nwindowSetDimensions(window, width, height));
}

bool GetNativeWindowSize(void* native_window, std::uint32_t& width, std::uint32_t& height) {
    NWindow* window = static_cast<NWindow*>(native_window);
    if (window == nullptr || !nwindowIsValid(window)) {
        return false;
    }
    u32 w = 0;
    u32 h = 0;
    if (R_FAILED(nwindowGetDimensions(window, &w, &h))) {
        return false;
    }
    width = w;
    height = h;
    return true;
}

#else

bool IsDocked() {
    return false;
}

OutputSize GetOutputSize() {
    return {1280, 720};
}

void ReleaseDisplayLayer(void*) {}

bool SetNativeWindowSize(void*, std::uint32_t, std::uint32_t) {
    return false;
}

bool GetNativeWindowSize(void*, std::uint32_t&, std::uint32_t&) {
    return false;
}

#endif

} // namespace Common::Horizon
