// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>

#include "citra_switch/banner/banner_file.h"

namespace SwitchFrontend::Banner {

class Player {
public:
    Player();
    ~Player();

    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    void Play(std::shared_ptr<const Sound> sound);
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace SwitchFrontend::Banner
