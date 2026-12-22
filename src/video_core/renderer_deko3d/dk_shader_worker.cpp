// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <utility>
#include "common/deko3d_name.h"
#include "common/horizon_thread.h"
#include "common/thread.h"
#include "video_core/renderer_deko3d/dk_shader_worker.h"

namespace Deko3D {

namespace {
constexpr std::chrono::seconds StaleAfter{2};
}

ShaderWorker::ShaderWorker() : thread{[this] { Run(); }} {}

ShaderWorker::~ShaderWorker() {
    {
        std::scoped_lock lock{mutex};
        stop = true;
        jobs.clear();
    }
    cv.notify_one();
    thread.join();
}

void ShaderWorker::Enqueue(ShaderCompiler::Stage stage, u64 hash, ShaderSource source,
                           std::string name) {
    {
        std::scoped_lock lock{mutex};
        jobs.push_back({stage, hash, std::move(source), std::move(name),
                        std::chrono::steady_clock::now()});
    }
    cv.notify_one();
}

void ShaderWorker::Touch(ShaderCompiler::Stage stage, u64 hash) {
    std::scoped_lock lock{mutex};
    const auto it = std::ranges::find_if(
        jobs, [&](const Job& job) { return job.stage == stage && job.hash == hash; });
    if (it != jobs.end()) {
        it->last_wanted = std::chrono::steady_clock::now();
    }
}

std::vector<ShaderWorker::Result> ShaderWorker::Collect() {
    std::scoped_lock lock{mutex};
    return std::exchange(results, {});
}

std::optional<ShaderWorker::Job> ShaderWorker::TakeNext() {
    const auto now = std::chrono::steady_clock::now();
    std::erase_if(jobs, [&](const Job& job) {
        if (now - job.last_wanted <= StaleAfter) {
            return false;
        }
        results.push_back({job.stage, job.hash, std::nullopt, 0, true});
        return true;
    });
    if (jobs.empty()) {
        return std::nullopt;
    }
    const auto best = std::ranges::max_element(jobs, [](const Job& a, const Job& b) {
        const bool a_vertex = a.stage == ShaderCompiler::Stage::Vertex;
        const bool b_vertex = b.stage == ShaderCompiler::Stage::Vertex;
        if (a_vertex != b_vertex) {
            return b_vertex;
        }
        return a.last_wanted < b.last_wanted;
    });
    Job job = std::move(*best);
    jobs.erase(best);
    return job;
}

void ShaderWorker::Run() {
    Common::SetCurrentThreadName(DEKO3D_NAME ":ShaderWorker");
    Common::Horizon::PinShaderWorkerThread();
    while (true) {
        std::optional<Job> next;
        {
            std::unique_lock lock{mutex};
            cv.wait(lock, [this] { return stop || !jobs.empty(); });
            if (stop) {
                return;
            }
            next = TakeNext();
        }
        if (!next) {
            continue;
        }
        const Job& job = *next;
        auto dksh = ShaderCompiler::CompileSource(job.stage, job.source, job.name);
        const u64 source_hash = HashSource(job.source);
        std::scoped_lock lock{mutex};
        results.push_back({job.stage, job.hash, std::move(dksh), source_hash});
    }
}

} // namespace Deko3D
