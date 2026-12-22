// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>

#include "citra_switch/banner/banner_view.h"
#include "common/horizon_thread.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr std::chrono::milliseconds LoadDelay{200};
constexpr std::chrono::milliseconds SoundDelay{500};
constexpr float FramesPerSecond = 60.0f;
constexpr float LongestStep = 0.1f;
constexpr float Aspect = 480.0f / 288.0f;
constexpr std::size_t CachedBanners = 16;

} // namespace

BannerView::BannerView() = default;

BannerView::~BannerView() {
    if (worker.joinable()) {
        worker.join();
    }
}

void BannerView::Select(const std::string& path, Language language) {
    if (path == wanted && language == wanted_language) {
        return;
    }
    wanted = path;
    wanted_language = language;
    selected_at = Clock::now();
    player.Stop();
    pending_sound.reset();
    has_frame = false;
    loaded.clear();
}

BannerView::Status BannerView::GetStatus() const {
    if (wanted.empty()) {
        return Status::Unavailable;
    }
    if (loaded != wanted) {
        return Status::Loading;
    }
    return has_model ? Status::Ready : Status::Unavailable;
}

void BannerView::StartLoading() {
    worker_path = wanted;
    worker_language = wanted_language;
    worker_done = false;
    worker = std::thread([this, language = wanted_language] {
        Common::Horizon::PinCurrentThreadPreferred(
            {Common::Horizon::CoreEmu, Common::Horizon::CoreAudio});
        worker_result = LoadTitleBanner(worker_path, language);
        worker_done = true;
    });
}

void BannerView::FinishLoading() {
    worker.join();
    LoadedBanner result = std::move(worker_result);
    worker_result = {};
    Entry entry{worker_path, worker_language, nullptr, nullptr};
    if (!result.scenes.empty()) {
        entry.scenes = std::make_shared<const std::vector<Scene>>(std::move(result.scenes));
    }
    if (!result.sound.samples.empty()) {
        entry.sound = std::make_shared<const Sound>(std::move(result.sound));
    }
    cache.push_front(std::move(entry));
    if (cache.size() > CachedBanners) {
        cache.pop_back();
    }
}

const BannerView::Entry* BannerView::Cached() {
    for (auto entry = cache.begin(); entry != cache.end(); ++entry) {
        if (entry->path == wanted && entry->language == wanted_language) {
            cache.splice(cache.begin(), cache, entry);
            return &cache.front();
        }
    }
    return nullptr;
}

void BannerView::Show(const Entry& entry) {
    loaded = wanted;
    loaded_at = Clock::now();
    ticked_at = loaded_at;
    spin.Reset();
    has_frame = false;
    has_model = false;
    pending_sound = entry.sound;
    if (!entry.scenes || renderer_failed) {
        return;
    }
    if (!renderer) {
        renderer = Renderer::Create();
        renderer_failed = !renderer;
    }
    if (renderer) {
        renderer->SetScenes(entry.scenes);
        has_model = renderer->HasScenes();
    }
}

void BannerView::Tick(bool on_screen, bool animate, bool sound) {
    if (worker.joinable() && worker_done) {
        FinishLoading();
    }
    if (!on_screen || (!animate && !sound)) {
        player.Stop();
        pending_sound.reset();
        return;
    }
    const Clock::time_point now = Clock::now();
    if (!wanted.empty() && loaded != wanted && now - selected_at >= LoadDelay) {
        if (const Entry* entry = Cached()) {
            Show(*entry);
        } else if (!worker.joinable()) {
            StartLoading();
        }
    }
    if (loaded != wanted) {
        return;
    }
    if (!sound) {
        player.Stop();
    } else if (pending_sound && now - selected_at >= SoundDelay) {
        player.Play(std::move(pending_sound));
        pending_sound.reset();
    }
    if (animate && has_model) {
        const std::chrono::duration<float> elapsed = now - loaded_at;
        const std::chrono::duration<float> step = now - ticked_at;
        const float seconds = std::clamp(step.count(), 0.0f, LongestStep);
        ticked_at = now;
        spin.Feed(PollLauncherMotion(), seconds);
        spin.Advance(seconds);
        renderer->Render(elapsed.count() * FramesPerSecond, spin.Angle());
        has_frame = true;
    }
}

void BannerView::draw(NVGcontext* vg, float x, float y, float width, float height,
                      brls::Style style, brls::FrameContext* ctx) {
    if (!has_frame) {
        return;
    }
    float draw_width = width;
    float draw_height = width / Aspect;
    if (draw_height > height) {
        draw_height = height;
        draw_width = height * Aspect;
    }
    const float scale = brls::Application::windowScale;
    renderer->Composite((x + (width - draw_width) / 2) * scale,
                        (y + (height - draw_height) / 2) * scale, draw_width * scale,
                        draw_height * scale);
}

} // namespace SwitchFrontend::Banner
