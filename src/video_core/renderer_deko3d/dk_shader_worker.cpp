// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <utility>
#include "common/deko3d_name.h"
#include "common/horizon_thread.h"
#include "common/thread.h"
#include "video_core/renderer_deko3d/dk_shader_worker.h"

namespace Deko3D {

ShaderWorker::ShaderWorker() : thread{[this] { Run(); }} {}

ShaderWorker::~ShaderWorker() {
    {
        std::scoped_lock lock{mutex};
        stop = true;
        fragment_jobs.clear();
        vertex_jobs.clear();
    }
    cv.notify_one();
    thread.join();
}

void ShaderWorker::Enqueue(ShaderCompiler::Stage stage, u64 hash, std::string source,
                           std::string name) {
    {
        std::scoped_lock lock{mutex};
        // A pending fragment shader means drawing with the ubershader, which is far costlier
        // than just using the software vertex path, so don't.
        auto& queue = stage == ShaderCompiler::Stage::Fragment ? fragment_jobs : vertex_jobs;
        queue.push_back({stage, hash, std::move(source), std::move(name)});
    }
    cv.notify_one();
}

std::vector<ShaderWorker::Result> ShaderWorker::Collect() {
    std::scoped_lock lock{mutex};
    return std::exchange(results, {});
}

void ShaderWorker::Run() {
    Common::SetCurrentThreadName(DEKO3D_NAME ":ShaderWorker");
    Common::Horizon::PinGraphicsSupportThread();
    while (true) {
        Job job;
        {
            std::unique_lock lock{mutex};
            cv.wait(lock,
                    [this] { return stop || !fragment_jobs.empty() || !vertex_jobs.empty(); });
            if (stop) {
                return;
            }
            auto& queue = fragment_jobs.empty() ? vertex_jobs : fragment_jobs;
            job = std::move(queue.front());
            queue.pop_front();
        }
        auto dksh = ShaderCompiler::CompileShader(job.stage, job.source, job.name);
        std::scoped_lock lock{mutex};
        results.push_back({job.stage, job.hash, std::move(dksh)});
    }
}

} // namespace Deko3D
