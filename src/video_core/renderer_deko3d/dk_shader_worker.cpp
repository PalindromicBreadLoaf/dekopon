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
        jobs.clear();
    }
    cv.notify_one();
    thread.join();
}

void ShaderWorker::Enqueue(ShaderCompiler::Stage stage, u64 hash, std::string source,
                           std::string name) {
    {
        std::scoped_lock lock{mutex};
        jobs.push_back({stage, hash, std::move(source), std::move(name)});
    }
    cv.notify_one();
}

std::vector<ShaderWorker::Result> ShaderWorker::Collect() {
    std::scoped_lock lock{mutex};
    return std::exchange(results, {});
}

void ShaderWorker::Run() {
    Common::SetCurrentThreadName(DEKO3D_NAME ":ShaderWorker");
    Common::Horizon::PinShaderWorkerThread();
    while (true) {
        Job job;
        {
            std::unique_lock lock{mutex};
            cv.wait(lock, [this] { return stop || !jobs.empty(); });
            if (stop) {
                return;
            }
            job = std::move(jobs.front());
            jobs.pop_front();
        }
        auto dksh = ShaderCompiler::CompileShader(job.stage, job.source, job.name);
        std::scoped_lock lock{mutex};
        results.push_back({job.stage, job.hash, std::move(dksh)});
    }
}

} // namespace Deko3D
