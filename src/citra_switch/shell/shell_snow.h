// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <chrono>

#include <borealis.hpp>

namespace SwitchFrontend::Shell {

class Snow {
public:
    Snow();

    void Draw(NVGcontext* vg, float x, float y, float width, float height, float alpha);

private:
    using Clock = std::chrono::steady_clock;

    struct Flake {
        float x;
        float y;
        float depth;
        float phase;
    };

    std::array<Flake, 90> flakes;
    Clock::time_point last_draw{};
    float time{};
};

class SnowFrame : public brls::AppletFrame {
public:
    explicit SnowFrame(brls::View* content);

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

private:
    const bool in_season;
};

} // namespace SwitchFrontend::Shell
