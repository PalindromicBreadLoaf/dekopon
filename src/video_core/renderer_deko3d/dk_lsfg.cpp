// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

#include <pthread.h>

#include <lsfg/backend/cache_load.hpp>
#include <lsfg/backend/device.hpp>
#include <lsfg/backend/executor.hpp>
#include <lsfg/backend/schedule.hpp>
#include <lsfg/common/cache_store.hpp>
#include <lsfg/common/dksh.hpp>
#include <lsfg/common/image_graph.hpp>
#include <lsfg/common/prepare.hpp>
#include <lsfg/common/sha256.hpp>

#include "common/file_util.h"
#include "common/horizon_thread.h"
#include "common/logging/log.h"
#include "video_core/frame_generation.h"
#include "video_core/renderer_deko3d/dk_lsfg.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"
#include "video_core/renderer_deko3d/uam_bridge.h"

// lsfg-nx's preparation compiles through whatever provides these.
namespace lsfg::dksh {

bool compiler_available() noexcept {
    return true;
}

ErrorCode compile(std::string_view glsl, Blob& out) {
    out = Blob{};
    if (glsl.empty()) {
        return ErrorCode::invalid_argument;
    }
    auto blob =
        Deko3D::ShaderCompiler::CompileShader(Deko3D::ShaderCompiler::Stage::Compute, glsl, "lsfg");
    if (!blob || blob->empty()) {
        return ErrorCode::shader_compile_failed;
    }
    out.bytes = std::move(*blob);
    return validate(out.bytes, out.program);
}

} // namespace lsfg::dksh

namespace Deko3D {

namespace {

constexpr std::size_t WorkerStackSize = 4 * 1024 * 1024;

std::string_view ErrorName(lsfg::ErrorCode code) {
    return lsfg::error_name(code);
}

std::string CacheDirectory(bool performance_mode) {
    return FileUtil::GetUserPath(FileUtil::UserPath::CacheDir) +
#ifdef __SWITCH2__
           "lsfg-drako3d/" +
#else
           "lsfg-deko3d/" +
#endif
           (performance_mode ? "performance" : "quality");
}

std::vector<u8> ReadDll() {
    const std::string path = VideoCore::GetLsfgShaderDllPath();
    FileUtil::IOFile file(path, "rb");
    if (!file.IsOpen()) {
        return {};
    }
    std::vector<u8> bytes(file.GetSize());
    if (file.ReadBytes(bytes.data(), bytes.size()) != bytes.size()) {
        return {};
    }
    return bytes;
}

bool LoadCache(bool performance_mode, lsfg::cache::Loaded& out) {
    const std::vector<u8> dll = ReadDll();
    if (dll.empty()) {
        LOG_ERROR(Render, "lsfg: {} is missing or unreadable", VideoCore::GetLsfgShaderDllPath());
        return false;
    }

    const std::string directory = CacheDirectory(performance_mode);
    const lsfg::Digest dll_hash = lsfg::sha256(dll);
    if (lsfg::succeeded(lsfg::cache::read(directory, out)) && out.header.dll_hash == dll_hash &&
        out.graph.config.performance == performance_mode) {
        LOG_INFO(Render, "lsfg: using the cache in {}", directory);
        return true;
    }

    LOG_INFO(Render, "lsfg: preparing Lossless.dll for {} mode",
             performance_mode ? "performance" : "quality");
    const auto started = std::chrono::steady_clock::now();
    lsfg::prepare::Options options{};
    options.graph.performance = performance_mode;
    lsfg::prepare::Result result;
    if (const auto code = lsfg::prepare::run(dll, options, result); !lsfg::succeeded(code)) {
        LOG_ERROR(Render, "lsfg: preparing Lossless.dll failed: {}", ErrorName(code));
        return false;
    }

    FileUtil::CreateFullPath(directory + "/");
    if (const auto code = lsfg::cache::write(directory, result.contents); !lsfg::succeeded(code)) {
        LOG_ERROR(Render, "lsfg: writing the cache to {} failed: {}", directory, ErrorName(code));
        return false;
    }
    if (const auto code = lsfg::cache::read(directory, out); !lsfg::succeeded(code)) {
        LOG_ERROR(Render, "lsfg: reading back the cache in {} failed: {}", directory,
                  ErrorName(code));
        return false;
    }

    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started)
            .count();
    LOG_INFO(Render, "lsfg: prepared {} modules in {} s", out.passes.size(), seconds);
    return true;
}

} // Anonymous namespace

struct FrameGenerator::Impl {
    struct Shape {
        u32 width{};
        u32 height{};
        u32 generated_frames{};
        u32 flow_percent{};

        bool operator==(const Shape&) const = default;
    };

    DkQueue queue;
    lsfg::backend::Device device;

    pthread_t worker{};
    bool worker_running{};
    std::atomic<bool> worker_done{};
    bool worker_success{};
    bool worker_mode{};
    lsfg::cache::Loaded pending;

    std::optional<bool> loaded_mode;
    std::optional<bool> failed_mode;
    lsfg::cache::Loaded cache;

    std::optional<Shape> shape;
    std::optional<Shape> failed_shape;
    lsfg::backend::Plan plan;
    lsfg::backend::Schedule schedule;
    lsfg::backend::Resources resources;
    std::vector<std::unique_ptr<lsfg::backend::Executor>> executors;
    u32 generated_images[MaxGeneratedFrames]{};
    u32 frames_since_reset{};

    Impl(DkDevice dk_device, DkQueue dk_queue, u32 frames_in_flight) : queue{dk_queue} {
        static_cast<void>(device.adopt(dk_device, dk_queue));
        executors.resize(frames_in_flight);
    }

    ~Impl() {
        JoinWorker();
        DestroyChain();
    }

    void JoinWorker() {
        if (worker_running) {
            pthread_join(worker, nullptr);
            worker_running = false;
        }
    }

    static void* RunWorker(void* self) {
        Impl& impl = *static_cast<Impl*>(self);
        Common::Horizon::PinGraphicsSupportThread();
        impl.pending = {};
        impl.worker_success = LoadCache(impl.worker_mode, impl.pending);
        impl.worker_done.store(true, std::memory_order_release);
        return nullptr;
    }

    void DestroyChain() {
        dkQueueWaitIdle(queue);
        for (auto& executor : executors) {
            executor.reset();
        }
        resources.destroy();
        plan = {};
        schedule = {};
        shape.reset();
    }

    void StartWorker(bool performance_mode) {
        worker_done = false;
        worker_mode = performance_mode;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, WorkerStackSize);
        worker_running = pthread_create(&worker, &attr, RunWorker, this) == 0;
        pthread_attr_destroy(&attr);
        if (!worker_running) {
            LOG_ERROR(Render, "lsfg: could not start the preparation thread");
            failed_mode = performance_mode;
        }
    }

    Status Load(bool performance_mode) {
        if (loaded_mode == performance_mode) {
            return Status::Ready;
        }
        if (worker_running) {
            if (!worker_done.load(std::memory_order_acquire)) {
                return Status::Loading;
            }
            JoinWorker();
            if (worker_success) {
                DestroyChain();
                cache = std::move(pending);
                loaded_mode = worker_mode;
                failed_mode.reset();
                failed_shape.reset();
            } else {
                failed_mode = worker_mode;
            }
            pending = {};
            return Load(performance_mode);
        }
        if (failed_mode == performance_mode) {
            return Status::Failed;
        }
        StartWorker(performance_mode);
        return Status::Loading;
    }

    bool Configure(const Shape& wanted) {
        if (shape == wanted) {
            return true;
        }
        if (failed_shape == wanted) {
            return false;
        }
        DestroyChain();
        if (!Build(wanted)) {
            DestroyChain();
            failed_shape = wanted;
            return false;
        }
        shape = wanted;
        frames_since_reset = 0;
        LOG_INFO(Render, "lsfg: chain ready at {}x{}, {} generated, flow {}%, {} KiB", wanted.width,
                 wanted.height, wanted.generated_frames, wanted.flow_percent,
                 resources.allocation().total() / 1024);
        return true;
    }

    bool Build(const Shape& wanted) {

        lsfg::graph::Config config = cache.graph.config;
        config.generated_frames = wanted.generated_frames;
        config.flow_numerator = wanted.flow_percent;
        config.flow_denominator = 100;
        if (const auto code = lsfg::graph::build(config, cache.graph); !lsfg::succeeded(code)) {
            LOG_ERROR(Render, "lsfg: building the chain failed: {}", ErrorName(code));
            return false;
        }

        const lsfg::backend::Request request{
            .config = config,
            .precision = lsfg::cache::Precision::high,
            .output = {.width = wanted.width, .height = wanted.height},
        };
        lsfg::backend::Rejection why;
        if (!lsfg::backend::accept(cache, request, plan, why)) {
            LOG_ERROR(Render, "lsfg: the chain was refused at {}x{}: {}", wanted.width,
                      wanted.height, why.reason);
            return false;
        }
        if (plan.max_scratch_bytes_per_warp > UamMaxPerWarpScratch) {
            LOG_ERROR(Render, "lsfg: the chain needs {} bytes of scratch per warp",
                      plan.max_scratch_bytes_per_warp);
            return false;
        }
        if (const auto code = lsfg::backend::schedule(cache.graph, schedule);
            !lsfg::succeeded(code)) {
            LOG_ERROR(Render, "lsfg: ordering the chain failed: {}", ErrorName(code));
            return false;
        }

        u32 generated = 0;
        for (u32 index = 0; index < plan.images.size(); ++index) {
            if (plan.images[index].role == lsfg::graph::ImageRole::generated &&
                generated < MaxGeneratedFrames) {
                generated_images[generated++] = index;
            }
        }
        if (generated != wanted.generated_frames) {
            LOG_ERROR(Render, "lsfg: the chain has {} destinations, expected {}", generated,
                      wanted.generated_frames);
            return false;
        }

        // The history images stand in for frames a hooked game would have lent the chain.
        const lsfg::backend::ResourceOptions options{.own_imported_images = true};
        if (const auto code = resources.create(device, cache, plan, options);
            !lsfg::succeeded(code)) {
            LOG_ERROR(Render, "lsfg: allocating the chain failed: {}", ErrorName(code));
            return false;
        }
        for (auto& executor : executors) {
            executor = std::make_unique<lsfg::backend::Executor>();
            if (const auto code = executor->create(device, cache, plan, resources, {});
                !lsfg::succeeded(code)) {
                LOG_ERROR(Render, "lsfg: creating a command buffer failed: {}", ErrorName(code));
                return false;
            }
        }
        return true;
    }

    u32 Record(u32 slot, DkCmdList& list) {
        list = 0;
        auto& executor = *executors[slot % executors.size()];
        const u32 phase = frames_since_reset % std::max(schedule.cycle, 1u);

        executor.begin();
        lsfg::ErrorCode code = executor.record_chain(schedule, phase);
        DkCmdList recorded = 0;
        if (const auto finished = executor.finish(recorded); lsfg::succeeded(code)) {
            code = finished;
        }
        if (!lsfg::succeeded(code)) {
            LOG_ERROR(Render, "lsfg: recording the chain failed: {}", ErrorName(code));
            failed_shape = shape;
            DestroyChain();
            return 0;
        }
        list = recorded;

        const bool warm = frames_since_reset >= schedule.warmup_frames;
        ++frames_since_reset;
        return warm ? shape->generated_frames : 0;
    }
};

FrameGenerator::FrameGenerator(DkDevice device, DkQueue queue, u32 frames_in_flight)
    : impl{std::make_unique<Impl>(device, queue, frames_in_flight)} {}

FrameGenerator::~FrameGenerator() = default;

FrameGenerator::Status FrameGenerator::Load(bool performance_mode) {
    return impl->Load(performance_mode);
}

bool FrameGenerator::Configure(u32 width, u32 height, u32 generated_frames, u32 flow_percent) {
    // Fun fact, setting the flow scale to low causes it to round down to 0.
    constexpr u32 MinFlowExtent = 128;
    const u32 shortest = std::max(std::min(width, height), 1u);
    const u32 floor_percent = (MinFlowExtent * 100 + shortest - 1) / shortest;
    return impl->Configure({
        .width = width,
        .height = height,
        .generated_frames = std::clamp(generated_frames, 1u, MaxGeneratedFrames),
        .flow_percent = std::clamp(std::max(flow_percent, floor_percent), 1u, 100u),
    });
}

const DkImage& FrameGenerator::NextSource() const {
    const u32 newest = impl->frames_since_reset % lsfg::graph::history_image_count;
    return *impl->resources.image(newest);
}

u32 FrameGenerator::Record(u32 slot, DkCmdList& list) {
    return impl->Record(slot, list);
}

const DkImage& FrameGenerator::Generated(u32 index) const {
    return *impl->resources.image(impl->generated_images[index]);
}

void FrameGenerator::ResetHistory() {
    impl->frames_since_reset = 0;
}

void FrameGenerator::ClearFailures() {
    impl->failed_mode.reset();
    impl->failed_shape.reset();
}

} // namespace Deko3D
