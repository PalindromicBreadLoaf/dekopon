// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <chrono>
#include <list>
#include <memory>
#include <string>
#include <thread>

#include <borealis.hpp>

#include "citra_switch/banner/banner_audio.h"
#include "citra_switch/banner/banner_loader.h"
#include "citra_switch/banner/banner_renderer.h"
#include "citra_switch/banner/banner_spin.h"

namespace SwitchFrontend::Banner {

/// Shows the highlighted title's banner and plays its jingle.
class BannerView : public brls::View {
public:
    enum class Status { Loading, Ready, Unavailable };

    BannerView();
    ~BannerView() override;

    void Select(const std::string& path, Language language);

    void Tick(bool on_screen, bool animate, bool sound);

    Status GetStatus() const;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

private:
    using Clock = std::chrono::steady_clock;

    struct Entry {
        std::string path;
        Language language{};
        std::shared_ptr<const std::vector<Scene>> scenes;
        std::shared_ptr<const Sound> sound;
    };

    void StartLoading();
    void FinishLoading();
    const Entry* Cached();
    void Show(const Entry& entry);

    std::list<Entry> cache;

    std::string wanted;
    Language wanted_language{};
    std::string loaded;
    Clock::time_point selected_at{};
    Clock::time_point loaded_at{};
    Clock::time_point ticked_at{};
    Spin spin;

    std::thread worker;
    std::atomic<bool> worker_done{false};
    std::string worker_path;
    Language worker_language{};
    LoadedBanner worker_result;

    std::unique_ptr<Renderer> renderer;
    bool renderer_failed{};
    bool has_frame{};
    bool has_model{};

    Player player;
    std::shared_ptr<const Sound> pending_sound;
};

} // namespace SwitchFrontend::Banner
