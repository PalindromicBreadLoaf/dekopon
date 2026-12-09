// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <memory>
#include <span>
#include <string_view>
#include <vector>
#include "common/math_util.h"
#include "video_core/rasterizer_cache/utils.h"
#include "video_core/renderer_deko3d/dk_common.h"
#include "video_core/renderer_deko3d/dk_memory.h"
#include "video_core/renderer_deko3d/dk_scheduler.h"

namespace Deko3D {

class Surface;
class TextureRuntime;

/// Runs the configured texture filter when a surface is upscaled.
class TextureFilterer {
public:
    explicit TextureFilterer(TextureRuntime& runtime);
    ~TextureFilterer();

    TextureFilterer(const TextureFilterer&) = delete;
    TextureFilterer& operator=(const TextureFilterer&) = delete;

    bool Filter(Surface& surface, const VideoCore::TextureBlit& blit);

private:
    enum class Program : u32 {
        Vertex,
        XGradient,
        YGradient,
        Refine,
        Bicubic,
        ScaleForce,
        Xbrz,
        Mmpx,
        Count,
    };
    static constexpr std::size_t NumPrograms = static_cast<std::size_t>(Program::Count);

    struct Shader {
        DkMemBlock memblock = nullptr;
        DkShader shader{};
        bool attempted = false;
    };

    struct Anime4KImages {
        DkImage xy{};
        DkImage lumad{};
        MemoryAllocation xy_allocation;
        MemoryAllocation lumad_allocation;
        u32 width = 0;
        u32 height = 0;
        u64 tick = 0;
    };

    struct Pass {
        const DkShader* fragment;
        std::span<const DkImageView> sources;
        std::span<const u32> samplers;
        DkImageView target;
        Common::Rectangle<u32> draw_rect;
        Common::Rectangle<u32> tex_rect;
        u32 tex_width;
        u32 tex_height;
        float res_scale;
    };

    const DkShader* GetShader(Program program);
    bool CreateData();
    bool FilterAnime4K(Surface& surface, const VideoCore::TextureBlit& blit);
    Anime4KImages* GetAnime4KImages(u32 width, u32 height);
    void Draw(const DkShader& vertex, const Pass& pass);

    TextureRuntime& runtime;
    std::array<Shader, NumPrograms> shaders{};
    DkMemBlock data = nullptr;
    u8* data_cpu = nullptr;
    DkGpuAddr data_gpu = 0;
    FencedRing ring;
    std::vector<std::unique_ptr<Anime4KImages>> anime4k_images;
};

} // namespace Deko3D
