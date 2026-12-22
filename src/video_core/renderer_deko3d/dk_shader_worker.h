// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "common/common_types.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"

namespace Deko3D {

// Compiles shaders to DKSH off the emulation thread.
class ShaderWorker {
public:
    struct Result {
        ShaderCompiler::Stage stage;
        u64 hash;
        std::optional<std::vector<u8>> dksh;
        u64 source_hash = 0;
        bool dropped = false;
    };

    ShaderWorker();
    ~ShaderWorker();

    ShaderWorker(const ShaderWorker&) = delete;
    ShaderWorker& operator=(const ShaderWorker&) = delete;

    void Enqueue(ShaderCompiler::Stage stage, u64 hash, ShaderSource source, std::string name);

    void Touch(ShaderCompiler::Stage stage, u64 hash);

    [[nodiscard]] std::vector<Result> Collect();

private:
    struct Job {
        ShaderCompiler::Stage stage;
        u64 hash;
        ShaderSource source;
        std::string name;
        std::chrono::steady_clock::time_point last_wanted;
    };

    void Run();
    std::optional<Job> TakeNext();

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<Job> jobs;
    std::vector<Result> results;
    bool stop = false;
    std::thread thread;
};

} // namespace Deko3D
