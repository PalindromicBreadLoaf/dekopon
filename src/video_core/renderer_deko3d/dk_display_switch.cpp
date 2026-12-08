// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <switch.h>

#include "common/horizon_display.h"
#include "video_core/renderer_deko3d/dk_display_switch.h"

namespace Deko3D {

DisplayDimensions QueryDisplayDimensions(bool high_refresh) {
    const Common::Horizon::OutputSize size = Common::Horizon::GetOutputSize();
    if (high_refresh && size.height > 1440) {
        return {2560, 1440};
    }
    return {size.width, size.height};
}

bool SetHighRefreshRequested(bool requested, bool vsync) {
#ifdef __SWITCH2__
    NWindow* const window = nwindowGetDefault();
    if (requested) {
        return R_SUCCEEDED(nwindowSetFrameRates(window, 120, 60, true));
    }
    return R_SUCCEEDED(nwindowSetSwapInterval(window, vsync ? 1 : 0));
#else
    (void)requested;
    (void)vsync;
    return false;
#endif
}

double QueryPresentRateHz() {
#ifdef __SWITCH2__
    u16 numerator = 0;
    u16 denominator = 0;
    if (R_SUCCEEDED(nwindowGetPresentInterval(nwindowGetDefault(), &numerator, &denominator)) &&
        numerator != 0 && denominator != 0) {
        return static_cast<double>(denominator) / numerator;
    }
#endif
    return 0.0;
}

} // namespace Deko3D
