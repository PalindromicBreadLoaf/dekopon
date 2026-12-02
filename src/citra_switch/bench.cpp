// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fmt/format.h>
#include "citra_switch/bench.h"
#include "citra_switch/config.h"
#include "citra_switch/horizon_sampler.h"
#include "common/file_util.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/loader/loader.h"

namespace SwitchFrontend::Bench {

namespace {

using Clock = std::chrono::steady_clock;

struct Run {
    std::string rom;
    std::string tag = "bench";
    int slot = -1;
    float load_delay = 6.0f;
    float warmup = 15.0f;
    float capture = 30.0f;
};

enum class Phase { Idle, Booting, Loading, Warmup, Capturing, Done };

std::optional<Run> s_run;
Phase s_phase = Phase::Idle;
Clock::time_point s_phase_start;
Clock::time_point s_last_poll;
unsigned int s_loads_before = 0;
bool s_last_poll_result = false;

std::string BenchPath() {
    return FileUtil::GetUserPath(FileUtil::UserPath::UserDir) + "bench.txt";
}

float Elapsed() {
    return std::chrono::duration<float>(Clock::now() - s_phase_start).count();
}

void Enter(Phase phase) {
    s_phase = phase;
    s_phase_start = Clock::now();
}

std::optional<Run> Parse(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "r");
    if (!file) {
        return std::nullopt;
    }
    Run run;
    char line[1024];
    while (std::fgets(line, sizeof(line), file)) {
        std::string text{line};
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
            text.pop_back();
        }
        const auto eq = text.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = text.substr(0, eq);
        const std::string value = text.substr(eq + 1);
        if (key == "rom") {
            run.rom = value;
        } else if (key == "tag") {
            run.tag = value;
        } else if (key == "slot") {
            run.slot = std::atoi(value.c_str());
        } else if (key == "load_delay") {
            run.load_delay = std::strtof(value.c_str(), nullptr);
        } else if (key == "warmup") {
            run.warmup = std::strtof(value.c_str(), nullptr);
        } else if (key == "capture") {
            run.capture = std::strtof(value.c_str(), nullptr);
        }
    }
    std::fclose(file);
    if (run.rom.empty()) {
        return std::nullopt;
    }
    return run;
}

void StartCapture() {
    u64 title_id = 0;
    auto& system = Core::System::GetInstance();
    if (system.IsPoweredOn()) {
        system.GetAppLoader().ReadProgramId(title_id);
    }
    const auto& settings = Settings::values;
    const std::string description = fmt::format(
        "bench {}, title {:016x}, slot {}, api {}, res {}x, fastmem {}, async gpu {}\n",
        s_run->tag, title_id, s_run->slot, static_cast<int>(settings.graphics_api.GetValue()),
        settings.resolution_factor.GetValue(), settings.fastmem.GetValue() ? "on" : "off",
        settings.async_gpu_emulation.GetValue() ? "on" : "off");
    StartProfileCapture(s_run->capture, description,
                        FileUtil::GetUserPath(FileUtil::UserPath::LogDir));
}

} // namespace

bool PendingExists() {
    const auto now = Clock::now();
    if (now - s_last_poll >= std::chrono::milliseconds(500)) {
        s_last_poll = now;
        s_last_poll_result = FileUtil::Exists(BenchPath());
    }
    return s_last_poll_result;
}

std::optional<std::string> TakePending() {
    const std::string path = BenchPath();
    auto run = Parse(path);
    if (!run) {
        return std::nullopt;
    }
    const std::string consumed = path + ".last";
    FileUtil::Delete(consumed);
    FileUtil::Rename(path, consumed);
    s_last_poll_result = false;
    s_run = std::move(run);
    s_phase = Phase::Idle;
    return s_run->rom;
}

void OnGameStarted() {
    if (s_run) {
        Enter(Phase::Booting);
    }
}

bool Tick() {
    if (!s_run) {
        return false;
    }
    switch (s_phase) {
    case Phase::Idle:
    case Phase::Done:
        return false;
    case Phase::Booting:
        if (Elapsed() < s_run->load_delay) {
            return false;
        }
        if (s_run->slot >= 0) {
            s_loads_before = CompletedStateLoads();
            RequestLoadState(static_cast<unsigned int>(s_run->slot));
            Enter(Phase::Loading);
        } else {
            Enter(Phase::Warmup);
        }
        return false;
    case Phase::Loading:
        if (CompletedStateLoads() != s_loads_before || Elapsed() > 120.0f) {
            Enter(Phase::Warmup);
        }
        return false;
    case Phase::Warmup:
        if (Elapsed() < s_run->warmup) {
            return false;
        }
        StartCapture();
        Enter(Phase::Capturing);
        return false;
    case Phase::Capturing:
        if (Elapsed() < 1.0f || IsProfileCaptureRunning()) {
            return false;
        }
        Enter(Phase::Done);
        s_run.reset();
        return true;
    }
    return false;
}

} // namespace SwitchFrontend::Bench
