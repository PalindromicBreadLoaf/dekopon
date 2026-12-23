// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <ctime>
#include <random>

#include "citra_switch/config.h"
#include "citra_switch/shell/shell_snow.h"

namespace SwitchFrontend::Shell {

namespace {

constexpr float kLongestStep = 0.1f;
constexpr float kTwoPi = 6.2831853f;
constexpr float kSwayDistance = 14.0f;

bool IsSnowSeason() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    if (!localtime_r(&now, &local)) {
        return false;
    }
    return local.tm_mon == 11 || local.tm_mon <= 1;
}

Snow& SharedSnow() {
    static Snow snow;
    return snow;
}

} // namespace

Snow::Snow() {
    std::minstd_rand rng{std::random_device{}()};
    std::uniform_real_distribution<float> unit{0.0f, 1.0f};
    for (Flake& flake : flakes) {
        flake = {unit(rng), unit(rng), unit(rng), unit(rng) * kTwoPi};
    }
    std::ranges::sort(flakes, {}, &Flake::depth);
}

void Snow::Draw(NVGcontext* vg, float x, float y, float width, float height, float alpha) {
    const auto now = Clock::now();
    const float step =
        std::min(std::chrono::duration<float>(now - last_draw).count(), kLongestStep);
    last_draw = now;
    time += step;

    const bool light = brls::Application::getThemeVariant() == brls::ThemeVariant::LIGHT;
    const NVGcolor colour = light ? nvgRGB(150, 178, 208) : nvgRGB(255, 255, 255);

    nvgSave(vg);
    nvgIntersectScissor(vg, x, y, width, height);
    for (Flake& flake : flakes) {
        const float radius = 1.2f + 2.8f * flake.depth;
        const float span = height + 2.0f * radius;
        flake.y += (25.0f + 55.0f * flake.depth) * step / span;
        flake.y -= std::floor(flake.y);

        const float sway =
            std::sin(time * (0.4f + 0.5f * flake.depth) + flake.phase) * kSwayDistance;
        nvgBeginPath(vg);
        nvgCircle(vg, x + flake.x * width + sway, y - radius + flake.y * span, radius);
        nvgFillColor(vg, nvgTransRGBAf(colour, (0.2f + 0.4f * flake.depth) * alpha));
        nvgFill(vg);
    }
    nvgRestore(vg);
}

SnowFrame::SnowFrame(brls::View* content)
    : brls::AppletFrame(content), in_season(IsSnowSeason()) {}

void SnowFrame::draw(NVGcontext* vg, float x, float y, float width, float height,
                     brls::Style style, brls::FrameContext* ctx) {
    if (in_season && IsMenuSnowEnabled()) {
        SharedSnow().Draw(vg, x, y, width, height, getAlpha());
    }
    brls::AppletFrame::draw(vg, x, y, width, height, style, ctx);
}

} // namespace SwitchFrontend::Shell
