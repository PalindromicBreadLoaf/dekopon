// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstring>
#include <string>
#include "common/alignment.h"
#include "common/assert.h"
#include "common/deko3d_name.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "video_core/host_shaders/texture_filtering/bicubic_frag.h"
#include "video_core/host_shaders/texture_filtering/mmpx_frag.h"
#include "video_core/host_shaders/texture_filtering/refine_frag.h"
#include "video_core/host_shaders/texture_filtering/scale_force_frag.h"
#include "video_core/host_shaders/texture_filtering/x_gradient_frag.h"
#include "video_core/host_shaders/texture_filtering/xbrz_freescale_frag.h"
#include "video_core/host_shaders/texture_filtering/y_gradient_frag.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"
#include "video_core/renderer_deko3d/dk_texture_filter.h"
#include "video_core/renderer_deko3d/dk_texture_runtime.h"

namespace Deko3D {

namespace {

constexpr u32 Anime4KScale = 2;
constexpr std::size_t MaxAnime4KImages = 4;

constexpr u32 LinearSampler = 0;
constexpr u32 NearestSampler = 1;
constexpr u32 NumSamplers = 2;
constexpr u32 MaxSources = 3;

constexpr u32 DataSize = 64 * 1024;
constexpr u32 RingBase = DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 SlotSize = 2 * DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 DescriptorOffset = DK_UNIFORM_BUF_ALIGNMENT;

#define FILTER_INFO_BLOCK                                                                          \
    "layout (binding = 0, std140) uniform FilterInfo {\n"                                          \
    "    vec2 tex_scale;\n"                                                                        \
    "    vec2 tex_offset;\n"                                                                       \
    "    float scale;\n"                                                                           \
    "};\n"

constexpr std::string_view VertexSource = "#version 460\n" FILTER_INFO_BLOCK R"(
layout (location = 0) out vec2 tex_coord;
void main() {
    const vec2 pos = vec2((gl_VertexID & 1) << 2, (gl_VertexID & 2) << 1);
    gl_Position = vec4(pos - 1.0, 0.0, 1.0);
    tex_coord = pos / 2.0 * tex_scale + tex_offset;
}
)";

struct FilterInfo {
    std::array<float, 2> tex_scale;
    std::array<float, 2> tex_offset;
    float res_scale;
};

std::string FragmentSource(std::string_view body) {
    std::string source = "#version 460\n";
    source += body;
    // glslang defines VULKAN which would incorrectly select the push constants deko3d doesn't have.
    constexpr std::string_view VulkanGuard = "#ifdef VULKAN";
    if (const auto pos = source.find(VulkanGuard); pos != std::string::npos) {
        source.replace(pos, VulkanGuard.size(), "#if 0");
    }
    constexpr std::string_view LooseScale = "layout(location = 2) uniform float scale;";
    if (const auto pos = source.find(LooseScale); pos != std::string::npos) {
        source.replace(pos, LooseScale.size(), FILTER_INFO_BLOCK);
    }
    return source;
}

} // Anonymous namespace

TextureFilterer::TextureFilterer(TextureRuntime& runtime_) : runtime{runtime_} {}

TextureFilterer::~TextureFilterer() {
    for (const Shader& shader : shaders) {
        if (shader.memblock != nullptr) {
            dkMemBlockDestroy(shader.memblock);
        }
    }
    if (data != nullptr) {
        dkMemBlockDestroy(data);
    }
}

const DkShader* TextureFilterer::GetShader(Program program) {
    Shader& entry = shaders[static_cast<std::size_t>(program)];
    if (entry.attempted) {
        return entry.memblock != nullptr ? &entry.shader : nullptr;
    }
    entry.attempted = true;

    std::string source;
    switch (program) {
    case Program::Vertex:
        source = VertexSource;
        break;
    case Program::XGradient:
        source = FragmentSource(HostShaders::X_GRADIENT_FRAG);
        break;
    case Program::YGradient:
        source = FragmentSource(HostShaders::Y_GRADIENT_FRAG);
        break;
    case Program::Refine:
        source = FragmentSource(HostShaders::REFINE_FRAG);
        break;
    case Program::Bicubic:
        source = FragmentSource(HostShaders::BICUBIC_FRAG);
        break;
    case Program::ScaleForce:
        source = FragmentSource(HostShaders::SCALE_FORCE_FRAG);
        break;
    case Program::Xbrz:
        source = FragmentSource(HostShaders::XBRZ_FREESCALE_FRAG);
        break;
    case Program::Mmpx:
        source = FragmentSource(HostShaders::MMPX_FRAG);
        break;
    default:
        return nullptr;
    }

    const auto stage = program == Program::Vertex ? ShaderCompiler::Stage::Vertex
                                                  : ShaderCompiler::Stage::Fragment;
    const auto dksh = ShaderCompiler::CompileShader(stage, source, "texture_filter");
    if (!dksh) {
        LOG_ERROR(Render, DEKO3D_NAME ": could not compile texture filter shader {}",
                  static_cast<u32>(program));
        return nullptr;
    }

    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(
        &maker, runtime.GetDevice(),
        Common::AlignUp(static_cast<u32>(dksh->size()) + DK_SHADER_CODE_UNUSABLE_SIZE,
                        DK_MEMBLOCK_ALIGNMENT));
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    entry.memblock = dkMemBlockCreate(&maker);
    if (entry.memblock == nullptr) {
        return nullptr;
    }
    std::memcpy(dkMemBlockGetCpuAddr(entry.memblock), dksh->data(), dksh->size());
    DkShaderMaker shader_maker;
    dkShaderMakerDefaults(&shader_maker, entry.memblock, 0);
    dkShaderInitialize(&entry.shader, &shader_maker);
    return &entry.shader;
}

bool TextureFilterer::CreateData() {
    if (data != nullptr) {
        return true;
    }
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, runtime.GetDevice(), DataSize);
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    data = dkMemBlockCreate(&maker);
    if (data == nullptr) {
        return false;
    }
    data_cpu = static_cast<u8*>(dkMemBlockGetCpuAddr(data));
    data_gpu = dkMemBlockGetGpuAddr(data);

    auto* const descriptors = reinterpret_cast<DkSamplerDescriptor*>(data_cpu);
    for (u32 i = 0; i < NumSamplers; ++i) {
        DkSampler sampler;
        dkSamplerDefaults(&sampler);
        sampler.minFilter = i == LinearSampler ? DkFilter_Linear : DkFilter_Nearest;
        sampler.magFilter = sampler.minFilter;
        sampler.wrapMode[0] = DkWrapMode_ClampToEdge;
        sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
        dkSamplerDescriptorInitialize(&descriptors[i], &sampler);
    }

    ring.Init(runtime.GetScheduler(), DataSize - RingBase);
    return true;
}

bool TextureFilterer::Filter(Surface& surface, const VideoCore::TextureBlit& blit) {
    using Settings::TextureFilter;
    const auto filter = Settings::values.texture_filter.GetValue();
    if (filter == TextureFilter::NoFilter) {
        return false;
    }
    if (blit.src_level != 0) {
        return true;
    }
    if (surface.Image(false) == surface.Image(true) || !CreateData()) {
        return false;
    }

    Program program;
    switch (filter) {
    case TextureFilter::Anime4K:
        return FilterAnime4K(surface, blit);
    case TextureFilter::Bicubic:
        program = Program::Bicubic;
        break;
    case TextureFilter::ScaleForce:
        program = Program::ScaleForce;
        break;
    case TextureFilter::xBRZ:
        program = Program::Xbrz;
        break;
    case TextureFilter::MMPX:
        program = Program::Mmpx;
        break;
    default:
        return false;
    }

    const DkShader* const vertex = GetShader(Program::Vertex);
    const DkShader* const fragment = GetShader(program);
    if (vertex == nullptr || fragment == nullptr) {
        return false;
    }

    const std::array sources = {surface.View(false, 0)};
    const std::array samplers = {LinearSampler};
    Draw(*vertex, {
                      .fragment = fragment,
                      .sources = sources,
                      .samplers = samplers,
                      .target = surface.View(true, 0),
                      .draw_rect = blit.dst_rect,
                      .tex_rect = blit.src_rect,
                      .tex_width = surface.width,
                      .tex_height = surface.height,
                      .res_scale = static_cast<float>(surface.res_scale),
                  });
    return true;
}

bool TextureFilterer::FilterAnime4K(Surface& surface, const VideoCore::TextureBlit& blit) {
    const DkShader* const vertex = GetShader(Program::Vertex);
    const DkShader* const x_gradient = GetShader(Program::XGradient);
    const DkShader* const y_gradient = GetShader(Program::YGradient);
    const DkShader* const refine = GetShader(Program::Refine);
    if (!vertex || !x_gradient || !y_gradient || !refine) {
        return false;
    }

    const u32 temp_width = surface.width * Anime4KScale;
    const u32 temp_height = surface.height * Anime4KScale;
    Anime4KImages* const images = GetAnime4KImages(temp_width, temp_height);
    if (images == nullptr) {
        return false;
    }

    // The refine pass reads two texels around the region.
    const auto expand = [&](const Common::Rectangle<u32>& rect, u32 amount) {
        const u32 left = std::min(rect.left, rect.right);
        const u32 right = std::max(rect.left, rect.right);
        const u32 bottom = std::min(rect.bottom, rect.top);
        const u32 top = std::max(rect.bottom, rect.top);
        return Common::Rectangle<u32>{left - std::min(left, amount),
                                      std::min(top + amount, temp_height),
                                      std::min(right + amount, temp_width),
                                      bottom - std::min(bottom, amount)};
    };
    const auto lumad_rect = expand(blit.src_rect * Anime4KScale, 2);
    const auto xy_rect = expand(lumad_rect, 1);

    DkImageView xy;
    DkImageView lumad;
    dkImageViewDefaults(&xy, &images->xy);
    dkImageViewDefaults(&lumad, &images->lumad);
    const DkImageView source = surface.View(false, 0);

    const std::array x_sources = {source, source, source};
    const std::array x_samplers = {LinearSampler, LinearSampler, LinearSampler};
    Draw(*vertex, {x_gradient, x_sources, x_samplers, xy, xy_rect, xy_rect, temp_width,
                   temp_height, 1.0f});

    const std::array y_sources = {source, source, xy};
    const std::array y_samplers = {LinearSampler, LinearSampler, NearestSampler};
    Draw(*vertex, {y_gradient, y_sources, y_samplers, lumad, lumad_rect, lumad_rect, temp_width,
                   temp_height, 1.0f});

    const std::array refine_sources = {source, lumad, xy};
    Draw(*vertex, {refine, refine_sources, y_samplers, surface.View(true, 0), blit.dst_rect,
                   blit.src_rect, surface.width, surface.height,
                   static_cast<float>(surface.res_scale)});
    return true;
}

TextureFilterer::Anime4KImages* TextureFilterer::GetAnime4KImages(u32 width, u32 height) {
    Scheduler& scheduler = runtime.GetScheduler();
    const u64 tick = scheduler.CurrentTick();
    for (const auto& images : anime4k_images) {
        if (images->width == width && images->height == height) {
            images->tick = tick;
            return images.get();
        }
    }

    while (anime4k_images.size() >= MaxAnime4KImages) {
        const auto oldest = std::min_element(
            anime4k_images.begin(), anime4k_images.end(),
            [](const auto& lhs, const auto& rhs) { return lhs->tick < rhs->tick; });
        if (!scheduler.IsFree((*oldest)->tick)) {
            break;
        }
        anime4k_images.erase(oldest);
    }

    auto images = std::make_unique<Anime4KImages>();
    images->width = width;
    images->height = height;
    images->tick = tick;

    const auto create = [&](DkImage& image, MemoryAllocation& allocation, DkImageFormat format) {
        DkImageLayoutMaker maker;
        dkImageLayoutMakerDefaults(&maker, runtime.GetDevice());
        maker.flags = DkImageFlags_UsageRender;
        maker.format = format;
        maker.dimensions[0] = width;
        maker.dimensions[1] = height;
        DkImageLayout layout;
        dkImageLayoutInitialize(&layout, &maker);
        allocation = runtime.ImagePool().Allocate(
            static_cast<u32>(dkImageLayoutGetSize(&layout)), dkImageLayoutGetAlignment(&layout));
        if (!allocation) {
            return false;
        }
        dkImageInitialize(&image, &layout, allocation.MemBlock(), allocation.Offset());
        return true;
    };
    if (!create(images->xy, images->xy_allocation, DkImageFormat_RG16_Float) ||
        !create(images->lumad, images->lumad_allocation, DkImageFormat_R16_Float)) {
        return nullptr;
    }
    return anime4k_images.emplace_back(std::move(images)).get();
}

void TextureFilterer::Draw(const DkShader& vertex, const Pass& pass) {
    ASSERT(pass.sources.size() <= MaxSources);
    const u32 slot = RingBase + ring.Allocate(SlotSize, SlotSize);

    const FilterInfo info{
        .tex_scale = {static_cast<float>(pass.tex_rect.GetWidth()) / pass.tex_width,
                      static_cast<float>(pass.tex_rect.GetHeight()) / pass.tex_height},
        .tex_offset = {static_cast<float>(pass.tex_rect.left) / pass.tex_width,
                       static_cast<float>(pass.tex_rect.bottom) / pass.tex_height},
        .res_scale = pass.res_scale,
    };
    std::memcpy(data_cpu + slot, &info, sizeof(info));

    auto* const descriptors =
        reinterpret_cast<DkImageDescriptor*>(data_cpu + slot + DescriptorOffset);
    std::array<DkResHandle, MaxSources> handles{};
    const u32 num_sources = static_cast<u32>(pass.sources.size());
    for (u32 i = 0; i < num_sources; ++i) {
        dkImageDescriptorInitialize(&descriptors[i], &pass.sources[i], false, false);
        handles[i] = dkMakeTextureHandle(i, pass.samplers[i]);
    }

    DkCmdBuf cmdbuf = runtime.TransferBegin(GpuWork::Blit);
    dkCmdBufBarrier(cmdbuf, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    const DkImageView* const color_target = &pass.target;
    dkCmdBufBindRenderTargets(cmdbuf, &color_target, 1, nullptr);
    const u32 x = std::min(pass.draw_rect.left, pass.draw_rect.right);
    const u32 y = std::min(pass.draw_rect.bottom, pass.draw_rect.top);
    const u32 width = pass.draw_rect.GetWidth();
    const u32 height = pass.draw_rect.GetHeight();
    const DkViewport viewport = {static_cast<float>(x),      static_cast<float>(y),
                                 static_cast<float>(width),  static_cast<float>(height),
                                 0.0f,                       1.0f};
    const DkScissor scissor = {x, y, width, height};
    dkCmdBufSetViewports(cmdbuf, 0, &viewport, 1);
    SetClipSpaceYDown(cmdbuf);
    dkCmdBufSetScissors(cmdbuf, 0, &scissor, 1);

    DkRasterizerState rasterizer_state;
    dkRasterizerStateDefaults(&rasterizer_state);
    rasterizer_state.cullMode = DkFace_None;
    DkColorState color_state;
    dkColorStateDefaults(&color_state);
    DkColorWriteState color_write_state;
    dkColorWriteStateDefaults(&color_write_state);
    DkDepthStencilState depth_stencil_state;
    dkDepthStencilStateDefaults(&depth_stencil_state);
    depth_stencil_state.depthTestEnable = false;
    depth_stencil_state.depthWriteEnable = false;
    dkCmdBufBindRasterizerState(cmdbuf, &rasterizer_state);
    dkCmdBufBindColorState(cmdbuf, &color_state);
    dkCmdBufBindColorWriteState(cmdbuf, &color_write_state);
    dkCmdBufBindDepthStencilState(cmdbuf, &depth_stencil_state);

    const DkShader* const programs[2] = {&vertex, pass.fragment};
    dkCmdBufBindShaders(cmdbuf, DkStageFlag_GraphicsMask, programs, 2);
    dkCmdBufBindImageDescriptorSet(cmdbuf, data_gpu + slot + DescriptorOffset, num_sources);
    dkCmdBufBindSamplerDescriptorSet(cmdbuf, data_gpu, NumSamplers);
    dkCmdBufBindUniformBuffer(cmdbuf, DkStage_Vertex, 0, data_gpu + slot,
                              DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmdbuf, DkStage_Fragment, 0, data_gpu + slot,
                              DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindTextures(cmdbuf, DkStage_Fragment, 0, handles.data(), num_sources);
    dkCmdBufBindVtxAttribState(cmdbuf, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmdbuf, nullptr, 0);
    dkCmdBufDraw(cmdbuf, DkPrimitive_Triangles, 3, 1, 0, 0);
    dkCmdBufBarrier(cmdbuf, DkBarrier_Fragments, DkInvalidateFlags_Image);
    ring.Retire();

    runtime.TransferEnd();
    runtime.MarkRenderPending();
}

} // namespace Deko3D
