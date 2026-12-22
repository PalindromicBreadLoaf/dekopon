// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <memory>
#include <vector>

#include "citra_switch/banner/banner_scene.h"

namespace SwitchFrontend::Banner {

/// Draws banners on the game select
class Renderer {
public:
    static std::unique_ptr<Renderer> Create();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    void SetScenes(std::shared_ptr<const std::vector<Scene>> scenes);
    bool HasScenes() const;

    void Render(float frame, float spin);

    void Composite(float x, float y, float width, float height);

private:
    struct Impl;
    Renderer();

    std::unique_ptr<Impl> impl;
};

} // namespace SwitchFrontend::Banner
