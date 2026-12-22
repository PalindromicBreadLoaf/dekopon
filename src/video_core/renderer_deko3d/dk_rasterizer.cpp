// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <fmt/format.h>
#include "common/deko3d_name.h"
#include "common/hash.h"
#include "common/horizon_profiling.h"
#include "common/logging/log.h"
#include "common/microprofile.h"
#include "common/settings.h"
#include "common/vector_math.h"
#include "core/core.h"
#include "core/loader/loader.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_external.h"
#include "video_core/renderer_deko3d/dk_common.h"
#include "video_core/renderer_deko3d/dk_rasterizer.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"
#include "video_core/renderer_deko3d/dk_shader_source.h"
#include "video_core/renderer_deko3d/pica_to_dk.h"
#include "video_core/shader/generator/pica_fs_config.h"
#include "video_core/shader/generator/shader_gen.h"
#include "video_core/shader/generator/shader_uniforms.h"
#include "video_core/texture/texture_decode.h"

MICROPROFILE_DEFINE(Deko3D_PrepareTextureUnits, DEKO3D_NAME, "PrepareTextureUnits", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_GetFragmentShader, DEKO3D_NAME, "GetFragmentShader", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_GetVertexShader, DEKO3D_NAME, "GetVertexShader", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_SetupVertexArray, DEKO3D_NAME, "SetupVertexArray", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_UploadUniforms, DEKO3D_NAME, "UploadUniforms", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_UpdateTextureDescriptors, DEKO3D_NAME, "UpdateTextureDescriptors", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_SyncFixedState, DEKO3D_NAME, "SyncFixedState", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_Framebuffer, DEKO3D_NAME, "Framebuffer", MP_RGB(100, 160, 220));
MICROPROFILE_DEFINE(Deko3D_Record, DEKO3D_NAME, "Record", MP_RGB(100, 160, 220));

namespace Deko3D {

namespace {

constexpr u32 StreamBufferSize = 8 * 1024 * 1024;
constexpr u32 UniformBufferSize = 2 * 1024 * 1024;
constexpr u32 TextureBufferSize = 2 * 1024 * 1024;
constexpr u32 ShaderCodeBlockSize = 1 * 1024 * 1024;

using TextureType = Pica::TexturingRegs::TextureConfig::TextureType;
using ScissorMode = Pica::RasterizerRegs::ScissorMode;

using VideoCore::SurfaceType;

DkVtxAttribState MakeAttrib(u32 buffer, u32 offset, DkVtxAttribSize size, DkVtxAttribType type) {
    DkVtxAttribState attrib;
    std::memset(&attrib, 0, sizeof(attrib));
    attrib.bufferId = buffer;
    attrib.offset = offset;
    attrib.size = size;
    attrib.type = type;
    return attrib;
}

DkVtxAttribSize AttribSize(u32 components) {
    switch (components) {
    case 1:
        return DkVtxAttribSize_1x32;
    case 2:
        return DkVtxAttribSize_2x32;
    case 3:
        return DkVtxAttribSize_3x32;
    default:
        return DkVtxAttribSize_4x32;
    }
}

} // Anonymous namespace

void RasterizerDeko3D::StreamBuffer::Create(DkDevice device, Scheduler& scheduler, u32 bytes) {
    size = AlignUp(bytes, DK_MEMBLOCK_ALIGNMENT);
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, size);
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    memblock = dkMemBlockCreate(&maker);
    cpu_addr = static_cast<u8*>(dkMemBlockGetCpuAddr(memblock));
    gpu_addr = dkMemBlockGetGpuAddr(memblock);
    ring.Init(scheduler, size);
}

void RasterizerDeko3D::StreamBuffer::Destroy() {
    if (memblock != nullptr) {
        dkMemBlockDestroy(memblock);
        memblock = nullptr;
    }
}

RasterizerDeko3D::RasterizerDeko3D(Memory::MemorySystem& memory, Pica::PicaCore& pica,
                                   VideoCore::CustomTexManager& custom_tex_manager,
                                   VideoCore::RendererBase& renderer, DkDevice device_,
                                   DkQueue queue_, TextureRuntime& runtime_)
    : VideoCore::RasterizerAccelerated{memory, pica}, device{device_}, queue{queue_},
      runtime{runtime_}, scheduler{runtime_.GetScheduler()},
      res_cache{memory, custom_tex_manager, runtime_, regs, renderer} {

    stream_buffer.Create(device, scheduler, StreamBufferSize);
    uniform_buffer.Create(device, scheduler, UniformBufferSize);
    texture_buffer.Create(device, scheduler, TextureBufferSize);
    texture_lf_buffer.Create(device, scheduler, TextureBufferSize);

    const u32 image_bytes = NumImageDescriptors * static_cast<u32>(sizeof(DkImageDescriptor));
    const u32 sampler_bytes =
        NumSamplerDescriptors * static_cast<u32>(sizeof(DkSamplerDescriptor));
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device,
                            AlignUp(image_bytes + sampler_bytes, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    descriptor_memblock = dkMemBlockCreate(&maker);
    auto* const descriptor_base = static_cast<u8*>(dkMemBlockGetCpuAddr(descriptor_memblock));
    image_descriptors = reinterpret_cast<DkImageDescriptor*>(descriptor_base);
    sampler_descriptors = reinterpret_cast<DkSamplerDescriptor*>(descriptor_base + image_bytes);
    image_descriptor_set = dkMemBlockGetGpuAddr(descriptor_memblock);
    sampler_descriptor_set = image_descriptor_set + image_bytes;
    image_slot_ring.Init(scheduler, NumImageDescriptors - FirstDynamicImageSlot);

    spirv_fragment_shaders = Settings::values.spirv_shader_gen.GetValue();
    async_fragment_shaders = Settings::values.async_shader_compilation.GetValue();
    async_vertex_shaders = Settings::values.async_vertex_shader_compilation.GetValue();
    if (async_fragment_shaders || async_vertex_shaders) {
        shader_worker = std::make_unique<ShaderWorker>();
    }

    LoadUberShader();
    CreateNullResources();
    SetupStaticDescriptors();

}

RasterizerDeko3D::~RasterizerDeko3D() {
    scheduler.Finish();
    stream_buffer.Destroy();
    uniform_buffer.Destroy();
    texture_buffer.Destroy();
    texture_lf_buffer.Destroy();
    if (descriptor_memblock != nullptr) {
        dkMemBlockDestroy(descriptor_memblock);
    }
    if (code_memblock != nullptr) {
        dkMemBlockDestroy(code_memblock);
    }
    for (DkMemBlock block : shader_code_arena) {
        dkMemBlockDestroy(block);
    }
}

void RasterizerDeko3D::LoadUberShader() {
    struct Spec {
        DkShader& shader;
        const char* path;
    };
    const std::array<Spec, 2> specs{{
        {uber_vsh, "romfs:/shaders/ubershader_vsh.dksh"},
        {uber_fsh, "romfs:/shaders/ubershader_fsh.dksh"},
    }};

    std::array<std::vector<u8>, 2> blobs{};
    std::array<u32, 2> offsets{};
    u32 total = 0;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        std::FILE* file = std::fopen(specs[i].path, "rb");
        if (file == nullptr) {
            LOG_ERROR(Render, DEKO3D_NAME ": could not open ubershader {}", specs[i].path);
            return;
        }
        std::fseek(file, 0, SEEK_END);
        const long fsize = std::ftell(file);
        std::rewind(file);
        if (fsize <= 0) {
            std::fclose(file);
            return;
        }
        blobs[i].resize(static_cast<std::size_t>(fsize));
        const std::size_t read = std::fread(blobs[i].data(), 1, blobs[i].size(), file);
        std::fclose(file);
        if (read != blobs[i].size()) {
            return;
        }
        offsets[i] = total;
        total += AlignUp(static_cast<u32>(fsize), DK_SHADER_CODE_ALIGNMENT);
    }

    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device,
                            AlignUp(total + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT));
    maker.flags =
        DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    code_memblock = dkMemBlockCreate(&maker);
    auto* const base = static_cast<u8*>(dkMemBlockGetCpuAddr(code_memblock));
    for (std::size_t i = 0; i < specs.size(); ++i) {
        std::memcpy(base + offsets[i], blobs[i].data(), blobs[i].size());
        DkShaderMaker shader_maker;
        dkShaderMakerDefaults(&shader_maker, code_memblock, offsets[i]);
        dkShaderInitialize(&specs[i].shader, &shader_maker);
    }
    shaders_ok = true;
}

void RasterizerDeko3D::CreateNullResources() {
    const FormatTuple tuple = {DkImageFormat_RGBA8_Unorm,
                               DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine};

    DkImageLayoutMaker maker;
    dkImageLayoutMakerDefaults(&maker, device);
    maker.flags = tuple.usage_flags;
    maker.format = tuple.format;
    maker.dimensions[0] = 1;
    maker.dimensions[1] = 1;
    DkImageLayout layout_2d;
    dkImageLayoutInitialize(&layout_2d, &maker);
    null_2d_alloc = runtime.ImagePool().Allocate(
        static_cast<u32>(dkImageLayoutGetSize(&layout_2d)), dkImageLayoutGetAlignment(&layout_2d));
    dkImageInitialize(&null_2d_image, &layout_2d, null_2d_alloc.MemBlock(), null_2d_alloc.Offset());

    dkImageLayoutMakerDefaults(&maker, device);
    maker.type = DkImageType_Cubemap;
    maker.flags = tuple.usage_flags;
    maker.format = tuple.format;
    maker.dimensions[0] = 1;
    maker.dimensions[1] = 1;
    DkImageLayout layout_cube;
    dkImageLayoutInitialize(&layout_cube, &maker);
    null_cube_alloc = runtime.ImagePool().Allocate(
        static_cast<u32>(dkImageLayoutGetSize(&layout_cube)),
        dkImageLayoutGetAlignment(&layout_cube));
    dkImageInitialize(&null_cube_image, &layout_cube, null_cube_alloc.MemBlock(),
                      null_cube_alloc.Offset());
}

void RasterizerDeko3D::SetupStaticDescriptors() {
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = DkFilter_Nearest;
    sampler.magFilter = DkFilter_Nearest;
    sampler.wrapMode[0] = DkWrapMode_ClampToEdge;
    sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
    sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize(&sampler_descriptors[GenericSampler], &sampler);

    // Buffer-texture descriptors over the whole LUT streams.
    const auto make_buffer_desc = [&](u32 slot, const StreamBuffer& buffer, DkImageFormat format,
                                      u32 texel_bytes) {
        DkImageLayoutMaker maker;
        dkImageLayoutMakerDefaults(&maker, device);
        maker.type = DkImageType_Buffer;
        maker.format = format;
        maker.dimensions[0] = buffer.size / texel_bytes;
        DkImageLayout layout;
        dkImageLayoutInitialize(&layout, &maker);

        DkImage image;
        dkImageInitialize(&image, &layout, buffer.memblock, 0);
        DkImageView view;
        dkImageViewDefaults(&view, &image);
        dkImageDescriptorInitialize(&image_descriptors[slot], &view, false, false);
    };
    make_buffer_desc(LutLfImageSlot, texture_lf_buffer, DkImageFormat_RG32_Float, 8);
    make_buffer_desc(LutRgImageSlot, texture_buffer, DkImageFormat_RG32_Float, 8);
    make_buffer_desc(LutRgbaImageSlot, texture_buffer, DkImageFormat_RGBA32_Float, 16);

    DkImageView null_view;
    dkImageViewDefaults(&null_view, &null_2d_image);
    dkImageDescriptorInitialize(&image_descriptors[NullImageSlot], &null_view, false, false);

    // TODO: Wire cube textures
    DkImageView cube_view;
    dkImageViewDefaults(&cube_view, &null_cube_image);
    dkImageDescriptorInitialize(&image_descriptors[NullCubeImageSlot], &cube_view, false, false);
}

void RasterizerDeko3D::BeginCommandList() {
    ++vertex_epoch;
}

void RasterizerDeko3D::TickFrame() {
    res_cache.TickFrame();
}

u8* RasterizerDeko3D::MapStream(StreamBuffer& buf, u32 bytes, u32 alignment, u32& out_offset,
                                bool* out_wrapped) {
    if (bytes > buf.size) {
        LOG_ERROR(Render, DEKO3D_NAME ": stream map of {} bytes exceeds buffer size {}", bytes,
                  buf.size);
        out_offset = 0;
        return nullptr;
    }
    bool wrapped = false;
    out_offset = buf.ring.Allocate(bytes, alignment, &wrapped);
    if (wrapped) {
        static Common::HorizonProfiling::Counter stream_wraps{"dk.wraps.stream"};
        static Common::HorizonProfiling::Counter uniform_wraps{"dk.wraps.uniform"};
        static Common::HorizonProfiling::Counter lut_wraps{"dk.wraps.lut"};
        static Common::HorizonProfiling::Counter lut_lf_wraps{"dk.wraps.lut_lf"};
        (&buf == &stream_buffer    ? stream_wraps
         : &buf == &uniform_buffer ? uniform_wraps
         : &buf == &texture_buffer ? lut_wraps
                                   : lut_lf_wraps)
            .Add();
    }
    if (wrapped && &buf == &uniform_buffer) {
        uniforms_stale = true;
    }
    if (wrapped && &buf == &stream_buffer) {
        ++vertex_epoch;
    }
    if (out_wrapped != nullptr) {
        *out_wrapped = wrapped;
    }
    return buf.cpu_addr + out_offset;
}

void RasterizerDeko3D::SyncDepthRange() {
    // PICA depth is offset - scale * z_ndc, so an affine map viewport can apply itself. Ranges
    // outside [0, 1] keep standard shader computation.
    const float scale = Pica::f24::FromRaw(regs.rasterizer.viewport_depth_range).ToFloat32();
    const float offset = Pica::f24::FromRaw(regs.rasterizer.viewport_depth_near_plane).ToFloat32();
    const float far = offset - scale;
    depth_from_viewport = offset >= 0.0f && offset <= 1.0f && far >= 0.0f && far <= 1.0f;
    if (depth_from_viewport) {
        viewport_near = offset;
        viewport_far = far;
        if (fs_data.depth_scale != -1.0f || fs_data.depth_offset != 0.0f) {
            fs_data.depth_scale = -1.0f;
            fs_data.depth_offset = 0.0f;
            fs_data_dirty = true;
        }
    } else {
        viewport_near = 0.0f;
        viewport_far = 1.0f;
        if (fs_data.depth_scale != scale || fs_data.depth_offset != offset) {
            fs_data.depth_scale = scale;
            fs_data.depth_offset = offset;
            fs_data_dirty = true;
        }
    }
}

void RasterizerDeko3D::SyncFixedState() {
    MICROPROFILE_SCOPE(Deko3D_SyncFixedState);
    const bool is_flipped = regs.framebuffer.framebuffer.IsFlipped();

    dkRasterizerStateDefaults(&rasterizer_state);
    rasterizer_state.cullMode = PicaToDk::CullMode(regs.rasterizer.cull_mode, is_flipped);
    rasterizer_state.frontFace = PicaToDk::FrontFace(regs.rasterizer.cull_mode);

    const auto& output_merger = regs.framebuffer.output_merger;
    dkColorStateDefaults(&color_state);
    const bool blend_enable = output_merger.alphablend_enable != 0;
    dkColorStateSetBlendEnable(&color_state, 0, blend_enable);
    color_state.logicOp =
        blend_enable ? DkLogicOp_Copy : PicaToDk::LogicOp(output_merger.logic_op);

    const u32 color_mask =
        regs.framebuffer.framebuffer.allow_color_write != 0 && !regs.framebuffer.IsShadowRendering()
            ? (output_merger.depth_color_mask >> 8) & 0xF
            : 0;
    dkColorWriteStateDefaults(&color_write_state);
    dkColorWriteStateSetMask(&color_write_state, 0, color_mask);

    dkBlendStateDefaults(&blend_state);
    const auto& blending = output_merger.alpha_blending;
    dkBlendStateSetOps(&blend_state, PicaToDk::BlendEquation(blending.blend_equation_rgb),
                       PicaToDk::BlendEquation(blending.blend_equation_a));
    const auto dest_factor = [](auto factor) {
        const auto dk_factor = PicaToDk::BlendFunc(factor);
        return dk_factor == DkBlendFactor_SrcAlphaSaturate ? DkBlendFactor_One : dk_factor;
    };
    dkBlendStateSetFactors(&blend_state, PicaToDk::BlendFunc(blending.factor_source_rgb),
                           dest_factor(blending.factor_dest_rgb),
                           PicaToDk::BlendFunc(blending.factor_source_a),
                           dest_factor(blending.factor_dest_a));
    blend_color = output_merger.blend_const.raw;

    const auto& stencil_test = output_merger.stencil_test;
    const bool stencil_enable = stencil_test.enable && regs.framebuffer.framebuffer.depth_format ==
                                                           Pica::FramebufferRegs::DepthFormat::D24S8;
    const bool depth_test_enabled =
        output_merger.depth_test_enable == 1 || output_merger.depth_write_enable == 1;
    const auto depth_compare = output_merger.depth_test_enable == 1
                                   ? output_merger.depth_test_func.Value()
                                   : Pica::FramebufferRegs::CompareFunc::Always;
    const bool depth_write = regs.framebuffer.framebuffer.allow_depth_stencil_write != 0 &&
                             output_merger.depth_write_enable != 0;

    dkDepthStencilStateDefaults(&depth_stencil_state);
    depth_stencil_state.depthTestEnable = depth_test_enabled;
    depth_stencil_state.depthWriteEnable = depth_write;
    depth_stencil_state.depthCompareOp = PicaToDk::CompareFunc(depth_compare);
    depth_stencil_state.stencilTestEnable = stencil_enable;
    depth_stencil_state.stencilFrontFailOp = PicaToDk::StencilOp(stencil_test.action_stencil_fail);
    depth_stencil_state.stencilFrontPassOp = PicaToDk::StencilOp(stencil_test.action_depth_pass);
    depth_stencil_state.stencilFrontDepthFailOp =
        PicaToDk::StencilOp(stencil_test.action_depth_fail);
    depth_stencil_state.stencilFrontCompareOp = PicaToDk::CompareFunc(stencil_test.func);
    depth_stencil_state.stencilBackFailOp = depth_stencil_state.stencilFrontFailOp;
    depth_stencil_state.stencilBackPassOp = depth_stencil_state.stencilFrontPassOp;
    depth_stencil_state.stencilBackDepthFailOp = depth_stencil_state.stencilFrontDepthFailOp;
    depth_stencil_state.stencilBackCompareOp = depth_stencil_state.stencilFrontCompareOp;

    stencil_reference = stencil_test.reference_value;
    stencil_compare_mask = stencil_test.input_mask;
    stencil_write_mask = regs.framebuffer.framebuffer.allow_depth_stencil_write != 0
                             ? static_cast<u8>(stencil_test.write_mask.Value())
                             : 0;
}

void RasterizerDeko3D::PrepareTextureUnits() {
    MICROPROFILE_SCOPE(Deko3D_PrepareTextureUnits);
    shadow_images.fill(nullptr);
    normal_map.image = nullptr;
    const auto pica_textures = regs.texturing.GetTextures();
    for (u32 unit = 0; unit < pica_textures.size(); ++unit) {
        const auto& texture = pica_textures[unit];
        if (!texture.enabled) {
            texture_units[unit].image = nullptr;
            continue;
        }
        if (unit == 0 && (regs.texturing.texture0.type == TextureType::Shadow2D ||
                          regs.texturing.texture0.type == TextureType::ShadowCube)) {
            texture_units[unit].image = nullptr;
            PrepareShadowTexture(texture);
            continue;
        }

        const bool cube = unit == 0 && regs.texturing.texture0.type ==
                                           Pica::TexturingRegs::TextureConfig::TextureCube;
        const Surface& surface =
            cube ? GetTextureCube(texture) : res_cache.GetTextureSurface(texture);
        TextureUnitRefs& refs = texture_units[unit];
        refs.image = surface.Image();
        refs.descriptor = surface.SampleDescriptor();
        refs.sampler = res_cache.GetSampler(texture.config).Descriptor();
        if (!cube && surface.HasNormalMap() && surface.NormalImage() != nullptr) {
            normal_map = {surface.NormalImage(), surface.NormalDescriptor(), refs.sampler};
        }
    }
}

bool RasterizerDeko3D::UsesCustomNormal() const {
    return normal_map.image != nullptr && !regs.lighting.disable;
}

const Surface& RasterizerDeko3D::GetTextureCube(
    const Pica::TexturingRegs::FullTextureConfig& texture) {
    using CubeFace = Pica::TexturingRegs::CubeFace;
    const VideoCore::TextureCubeConfig config = {
        .px = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveX),
        .nx = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeX),
        .py = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveY),
        .ny = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeY),
        .pz = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveZ),
        .nz = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeZ),
        .width = texture.config.width,
        .levels = texture.config.lod.max_level + 1,
        .format = texture.format,
    };
    return res_cache.GetTextureCube(config);
}

void RasterizerDeko3D::PrepareShadowTexture(const Pica::TexturingRegs::FullTextureConfig& texture) {
    using CubeFace = Pica::TexturingRegs::CubeFace;
    if (regs.texturing.texture0.type == TextureType::Shadow2D) {
        Surface& surface = res_cache.GetTextureSurface(texture);
        surface.flags |= VideoCore::SurfaceFlagBits::ShadowSource;
        for (u32 face = 0; face < 6; ++face) {
            SetShadowImage(face, surface.Image());
        }
        return;
    }
    auto info = Pica::Texture::TextureInfo::FromPicaRegister(texture.config, texture.format);
    for (u32 face = 0; face < 6; ++face) {
        info.physical_address = regs.texturing.GetCubePhysicalAddress(static_cast<CubeFace>(face));
        Surface& surface = res_cache.GetSurface(res_cache.GetTextureSurface(info));
        surface.flags |= VideoCore::SurfaceFlagBits::ShadowSource;
        SetShadowImage(face, surface.Image());
    }
}

void RasterizerDeko3D::SetShadowImage(u32 index, const DkImage* image) {
    shadow_images[index] = image;
    if (image == nullptr) {
        return;
    }

    DkImageView view;
    dkImageViewDefaults(&view, image);
    view.format = DkImageFormat_R32_Uint;
    view.mipLevelCount = 1;
    dkImageDescriptorInitialize(&shadow_descriptors[index], &view, true, false);
}

u32 RasterizerDeko3D::SamplerSlot(const DkSamplerDescriptor& sampler, bool& written) {
    SamplerKey key;
    std::memcpy(key.data(), &sampler, sizeof(key));
    if (const auto it = sampler_slots.find(key); it != sampler_slots.end()) {
        return it->second;
    }
    if (next_sampler_slot >= NumSamplerDescriptors) {
        scheduler.Finish();
        sampler_slots.clear();
        next_sampler_slot = GenericSampler + 1;
        for (auto& binding : unit_bindings) {
            binding.valid = false;
        }
    }
    const u32 slot = next_sampler_slot++;
    sampler_descriptors[slot] = sampler;
    sampler_slots.emplace(key, slot);
    written = true;
    return slot;
}

bool RasterizerDeko3D::UpdateTextureDescriptors() {
    MICROPROFILE_SCOPE(Deko3D_UpdateTextureDescriptors);
    const auto wanted = [this](u32 index) -> const DkImageDescriptor* {
        if (index == NormalMapBinding) {
            return normal_map.image != nullptr ? &normal_map.descriptor : nullptr;
        }
        if (index < texture_units.size()) {
            const TextureUnitRefs& refs = texture_units[index];
            return refs.image != nullptr ? &refs.descriptor : nullptr;
        }
        index -= static_cast<u32>(texture_units.size());
        return shadow_images[index] != nullptr ? &shadow_descriptors[index] : nullptr;
    };

    bool written = false;
    for (u32 unit = 0; unit < unit_bindings.size(); ++unit) {
        UnitBinding& binding = unit_bindings[unit];
        const DkImageDescriptor* const wanted_descriptor = wanted(unit);
        if (wanted_descriptor == nullptr) {
            binding.image_slot = NullImageSlot;
            binding.sampler_slot = GenericSampler;
            binding.valid = false;
            continue;
        }

        if (unit < texture_units.size()) {
            binding.sampler_slot = SamplerSlot(texture_units[unit].sampler, written);
        } else if (unit == NormalMapBinding) {
            binding.sampler_slot = SamplerSlot(normal_map.sampler, written);
        }
        const DkImageDescriptor& descriptor = *wanted_descriptor;
        if (binding.valid &&
            std::memcmp(&binding.descriptor, &descriptor, sizeof(descriptor)) == 0) {
            continue;
        }

        bool wrapped = false;
        const u32 slot = FirstDynamicImageSlot + image_slot_ring.Allocate(1, 1, &wrapped);
        if (wrapped) {
            for (auto& other : unit_bindings) {
                if (&other != &binding && other.image_slot >= FirstDynamicImageSlot) {
                    other.valid = false;
                }
            }
        }
        image_descriptors[slot] = descriptor;
        binding.descriptor = descriptor;
        binding.image_slot = slot;
        binding.valid = true;
        written = true;
    }

    for (u32 unit = 0; unit < unit_bindings.size(); ++unit) {
        UnitBinding& binding = unit_bindings[unit];
        if (const DkImageDescriptor* descriptor = wanted(unit); descriptor && !binding.valid) {
            const u32 slot = FirstDynamicImageSlot + image_slot_ring.Allocate(1, 1);
            binding.descriptor = *descriptor;
            image_descriptors[slot] = binding.descriptor;
            binding.image_slot = slot;
            binding.valid = true;
            written = true;
        }
    }
    return written;
}

void RasterizerDeko3D::TouchPersistentData() {
    const u64 tick = scheduler.CurrentTick();
    if (touched_tick == tick) {
        return;
    }
    touched_tick = tick;
    for (UnitBinding& binding : unit_bindings) {
        if (binding.valid && binding.image_slot >= FirstDynamicImageSlot) {
            const u32 slot = binding.image_slot - FirstDynamicImageSlot;
            image_slot_ring.Touch(slot, 1);
            if (image_slot_ring.IsDueForRelocation(slot)) {
                binding.valid = false;
            }
        }
    }
    for (const u32 offset : uniform_offsets) {
        if (offset != NoOffset) {
            uniform_buffer.ring.Touch(offset, 1);
            if (uniform_buffer.ring.IsDueForRelocation(offset)) {
                uniforms_stale = true;
            }
        }
    }
    for (std::size_t index = 0; index < lut_lf_offsets.size(); ++index) {
        const u32 offset = lut_lf_offsets[index];
        if (offset == NoOffset) {
            continue;
        }
        texture_lf_buffer.ring.Touch(offset, 256 * sizeof(Common::Vec2f));
        if (texture_lf_buffer.ring.IsDueForRelocation(offset)) {
            if (index < Pica::LightingRegs::NumLightingSampler) {
                pica.lighting.lut_dirty |= 1u << index;
            } else {
                pica.fog.lut_dirty = true;
            }
        }
    }
    for (const u32 offset : lut_offsets) {
        if (offset != NoOffset) {
            texture_buffer.ring.Touch(offset, 256 * sizeof(Common::Vec4f));
            if (texture_buffer.ring.IsDueForRelocation(offset)) {
                pica.proctex.table_dirty = Pica::PicaCore::ProcTex::TableAllDirty;
            }
        }
    }
}

void RasterizerDeko3D::InvalidateBoundState() {
    bound_state_valid = false;
    bound_color.reset();
    bound_depth.reset();
    bound_vsh = nullptr;
    bound_fsh = nullptr;
}


void RasterizerDeko3D::SyncAndUploadLUTsLF() {
    constexpr std::size_t max_size =
        sizeof(Common::Vec2f) * 256 * Pica::LightingRegs::NumLightingSampler +
        sizeof(Common::Vec2f) * 128; // fog

    if (!pica.lighting.lut_dirty && !pica.fog.lut_dirty) {
        return;
    }

    u32 offset = 0;
    bool wrapped = false;
    u8* buffer = MapStream(texture_lf_buffer, static_cast<u32>(max_size), sizeof(Common::Vec4f),
                           offset, &wrapped);
    if (buffer == nullptr) {
        return;
    }
    if (wrapped) {
        // The old texel offsets are about to be overwritten.
        pica.lighting.lut_dirty = pica.lighting.LutAllDirty;
        pica.fog.lut_dirty = true;
    }
    std::size_t bytes_used = 0;

    while (pica.lighting.lut_dirty) {
        const u32 index = std::countr_zero(pica.lighting.lut_dirty);
        pica.lighting.lut_dirty &= ~(1u << index);

        auto* new_data = reinterpret_cast<Common::Vec2f*>(buffer + bytes_used);
        const auto& source_lut = pica.lighting.luts[index];
        for (u32 i = 0; i < source_lut.size(); ++i) {
            new_data[i] = {source_lut[i].ToFloat(), source_lut[i].DiffToFloat()};
        }
        fs_data.lighting_lut_offset[index / 4][index % 4] =
            static_cast<int>((offset + bytes_used) / sizeof(Common::Vec2f));
        lut_lf_offsets[index] = offset + static_cast<u32>(bytes_used);
        fs_data_dirty = true;
        bytes_used += source_lut.size() * sizeof(Common::Vec2f);
    }

    if (pica.fog.lut_dirty) {
        auto* new_data = reinterpret_cast<Common::Vec2f*>(buffer + bytes_used);
        for (u32 i = 0; i < pica.fog.lut.size(); ++i) {
            new_data[i] = {pica.fog.lut[i].ToFloat(), pica.fog.lut[i].DiffToFloat()};
        }
        fs_data.fog_lut_offset = static_cast<int>((offset + bytes_used) / sizeof(Common::Vec2f));
        lut_lf_offsets.back() = offset + static_cast<u32>(bytes_used);
        fs_data_dirty = true;
        bytes_used += pica.fog.lut.size() * sizeof(Common::Vec2f);
        pica.fog.lut_dirty = false;
    }
    texture_lf_buffer.ring.Trim(offset, static_cast<u32>(bytes_used));
}

void RasterizerDeko3D::SyncAndUploadLUTs() {
    const auto& proctex = pica.proctex;
    constexpr std::size_t max_size = sizeof(Common::Vec2f) * 128 * 3 + // noise + color + alpha
                                     sizeof(Common::Vec4f) * 256 +     // proctex
                                     sizeof(Common::Vec4f) * 256;      // proctex diff

    if (!pica.proctex.table_dirty) {
        return;
    }

    u32 offset = 0;
    bool wrapped = false;
    u8* buffer = MapStream(texture_buffer, static_cast<u32>(max_size), sizeof(Common::Vec4f),
                           offset, &wrapped);
    if (buffer == nullptr) {
        return;
    }
    if (wrapped) {
        pica.proctex.table_dirty = pica.proctex.TableAllDirty;
    }
    std::size_t bytes_used = 0;

    const auto sync_value_lut =
        [&](const std::array<Pica::PicaCore::ProcTex::ValueEntry, 128>& lut, int& lut_offset,
            u32& live_offset) {
            auto* new_data = reinterpret_cast<Common::Vec2f*>(buffer + bytes_used);
            for (u32 i = 0; i < lut.size(); ++i) {
                new_data[i] = {lut[i].ToFloat(), lut[i].DiffToFloat()};
            }
            lut_offset = static_cast<int>((offset + bytes_used) / sizeof(Common::Vec2f));
            live_offset = offset + static_cast<u32>(bytes_used);
            fs_data_dirty = true;
            bytes_used += lut.size() * sizeof(Common::Vec2f);
        };

    if (pica.proctex.noise_lut_dirty) {
        sync_value_lut(proctex.noise_table, fs_data.proctex_noise_lut_offset, lut_offsets[0]);
    }
    if (pica.proctex.color_map_dirty) {
        sync_value_lut(proctex.color_map_table, fs_data.proctex_color_map_offset, lut_offsets[1]);
    }
    if (pica.proctex.alpha_map_dirty) {
        sync_value_lut(proctex.alpha_map_table, fs_data.proctex_alpha_map_offset, lut_offsets[2]);
    }

    if (pica.proctex.color_lut_dirty) {
        auto* new_data = reinterpret_cast<Common::Vec4f*>(buffer + bytes_used);
        for (u32 i = 0; i < proctex.color_table.size(); ++i) {
            new_data[i] = proctex.color_table[i].ToVector() / 255.0f;
        }
        fs_data.proctex_lut_offset = static_cast<int>((offset + bytes_used) / sizeof(Common::Vec4f));
        lut_offsets[3] = offset + static_cast<u32>(bytes_used);
        fs_data_dirty = true;
        bytes_used += proctex.color_table.size() * sizeof(Common::Vec4f);
    }
    if (pica.proctex.color_diff_lut_dirty) {
        auto* new_data = reinterpret_cast<Common::Vec4f*>(buffer + bytes_used);
        for (u32 i = 0; i < proctex.color_diff_table.size(); ++i) {
            new_data[i] = proctex.color_diff_table[i].ToVector() / 255.0f;
        }
        fs_data.proctex_diff_lut_offset =
            static_cast<int>((offset + bytes_used) / sizeof(Common::Vec4f));
        lut_offsets[4] = offset + static_cast<u32>(bytes_used);
        fs_data_dirty = true;
        bytes_used += proctex.color_diff_table.size() * sizeof(Common::Vec4f);
    }

    pica.proctex.table_dirty = 0;
    texture_buffer.ring.Trim(offset, static_cast<u32>(bytes_used));
}

bool RasterizerDeko3D::UploadShaderCode(const std::vector<u8>& dksh, DkShader& out) {
    const u32 size = AlignUp(static_cast<u32>(dksh.size()), DK_SHADER_CODE_ALIGNMENT);
    if (shader_code_block == nullptr ||
        shader_code_head + size + DK_SHADER_CODE_UNUSABLE_SIZE > shader_code_capacity) {
        const u32 capacity = std::max(
            ShaderCodeBlockSize,
            AlignUp(size + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT));
        DkMemBlockMaker maker;
        dkMemBlockMakerDefaults(&maker, device, capacity);
        maker.flags =
            DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
        shader_code_block = dkMemBlockCreate(&maker);
        if (shader_code_block == nullptr) {
            return false;
        }
        shader_code_arena.push_back(shader_code_block);
        shader_code_capacity = capacity;
        shader_code_head = 0;
    }

    auto* const base = static_cast<u8*>(dkMemBlockGetCpuAddr(shader_code_block));
    std::memcpy(base + shader_code_head, dksh.data(), dksh.size());
    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, shader_code_block, shader_code_head);
    dkShaderInitialize(&out, &maker);
    shader_code_head += size;
    return true;
}

void RasterizerDeko3D::LoadDefaultDiskResources(
    const std::atomic_bool& stop_loading, const VideoCore::DiskResourceLoadCallback& callback) {
    u64 program_id = 0;
    if (Core::System::GetInstance().GetAppLoader().ReadProgramId(program_id) ==
        Loader::ResultStatus::Success) {
        LoadDiskCache(program_id, stop_loading, callback);
    }
}

void RasterizerDeko3D::SwitchDiskResources(u64 title_id) {
    const std::atomic_bool stop_loading = false;
    LoadDiskCache(title_id, stop_loading, switch_disk_resources_callback);
}

void RasterizerDeko3D::LoadDiskCache(u64 program_id, const std::atomic_bool& stop_loading,
                                     const VideoCore::DiskResourceLoadCallback& callback) {
    if (!Settings::values.use_disk_shader_cache.GetValue()) {
        return;
    }
    if (callback) {
        callback(VideoCore::LoadCallbackStage::Prepare, 0, 0, "");
    }
    const auto entries = disk_cache.Open(program_id, spirv_fragment_shaders);
    std::size_t loaded = 0;
    std::vector<const ShaderDiskCache::Entry*> inputs;
    for (const auto& entry : entries) {
        if (entry.type == ShaderDiskCache::Type::VertexLink) {
            vertex_sources.emplace(entry.hash, entry.source_hash);
            continue;
        }
        if (entry.type == ShaderDiskCache::Type::VertexInput ||
            entry.type == ShaderDiskCache::Type::FragmentInput) {
            inputs.push_back(&entry);
            continue;
        }
        auto& shaders = entry.type == ShaderDiskCache::Type::VertexShader ? vertex_shaders
                                                                          : fragment_shaders;
        if (shaders.contains(entry.hash)) {
            continue;
        }
        DkShader shader{};
        if (UploadShaderCode(entry.data, shader)) {
            shaders.emplace(entry.hash, shader);
            ++loaded;
        }
    }

    std::erase_if(inputs, [this](const ShaderDiskCache::Entry* input) {
        const bool vertex = input->type == ShaderDiskCache::Type::VertexInput;
        return (vertex ? vertex_shaders : fragment_shaders).contains(input->hash);
    });
    std::size_t compiled = 0;
    for (const auto* input : inputs) {
        if (stop_loading) {
            break;
        }
        if (callback) {
            callback(VideoCore::LoadCallbackStage::Build, compiled, inputs.size(), "");
        }
        CompileCachedInput(*input);
        ++compiled;
    }
    LOG_INFO(Render, DEKO3D_NAME ": loaded {} and compiled {} of {} cached shaders for {:016X}",
             loaded, compiled, loaded + inputs.size(), program_id);
    if (callback) {
        callback(VideoCore::LoadCallbackStage::Complete, 0, 0, "");
    }
}

void RasterizerDeko3D::CompileCachedInput(const ShaderDiskCache::Entry& input) {
    const bool vertex = input.type == ShaderDiskCache::Type::VertexInput;
    std::optional<ShaderSource> source;
    if (vertex) {
        source = GenerateVertexSource(input.data);
    } else if (const auto fragment = FragmentInput::FromBytes(input.data)) {
        source = FragmentShaderKey{*fragment}.Generate(spirv_fragment_shaders);
    }
    if (!source) {
        return;
    }
    const auto stage = vertex ? ShaderCompiler::Stage::Vertex : ShaderCompiler::Stage::Fragment;
    const std::string name = fmt::format("{}_{:016x}", vertex ? "vs" : "fs", input.hash);
    InstallShader(stage, input.hash, HashSource(*source),
                  ShaderCompiler::CompileSource(stage, *source, name));
}

const DkShader* RasterizerDeko3D::GetFragmentShader() {
    MICROPROFILE_SCOPE(Deko3D_GetFragmentShader);
    const FragmentInput input{Pica::Shader::FSConfig{regs, false}, depth_from_viewport,
                              UsesCustomNormal()};
    const auto [known_key, new_input] = fragment_keys.try_emplace(input.Hash());
    if (new_input) {
        known_key->second = FragmentShaderKey{input}.Hash();
    }
    const u64 hash = known_key->second;
    if (const auto it = fragment_shaders.find(hash); it != fragment_shaders.end()) {
        return it->second ? &*it->second : nullptr;
    }

    if (async_fragment_shaders) {
        if (const DkShader* shader = CollectShaders(fragment_shaders, hash)) {
            return shader;
        }
        if (!pending_fragment_shaders.insert(hash).second) {
            shader_worker->Touch(ShaderCompiler::Stage::Fragment, hash);
            return nullptr;
        }
    }

    disk_cache.AppendInput(ShaderDiskCache::Type::FragmentInput, hash, input.Bytes());
    ShaderSource source = FragmentShaderKey{input}.Generate(spirv_fragment_shaders);
    const std::string name = fmt::format("fs_{:016x}", hash);
    if (async_fragment_shaders) {
        shader_worker->Enqueue(ShaderCompiler::Stage::Fragment, hash, std::move(source), name);
        return nullptr;
    }
    return InstallShader(ShaderCompiler::Stage::Fragment, hash, HashSource(source),
                         ShaderCompiler::CompileSource(ShaderCompiler::Stage::Fragment, source,
                                                       name));
}

const DkShader* RasterizerDeko3D::GetVertexShader() {
    MICROPROFILE_SCOPE(Deko3D_GetVertexShader);
    namespace Generator = Pica::Shader::Generator;

    Generator::PicaVSConfig config{regs, pica.vs_setup};
    constexpr u64 AccurateMulVariantSalt = 0x165667b19e3779f9ULL;
    const u64 config_hash = config.Hash() ^ (accurate_mul ? AccurateMulVariantSalt : 0);

    // Returns true if the source is already compiled, is known to be broken, or is being compiled.
    const DkShader* shader = nullptr;
    const auto find_source = [&](u64 hash) {
        auto it = vertex_shaders.find(hash);
        if (it == vertex_shaders.end() && async_vertex_shaders) {
            CollectShaders(vertex_shaders, hash);
            it = vertex_shaders.find(hash);
        }
        if (it != vertex_shaders.end()) {
            shader = it->second ? &*it->second : nullptr;
            return true;
        }
        if (pending_vertex_shaders.contains(hash)) {
            shader_worker->Touch(ShaderCompiler::Stage::Vertex, hash);
            return true;
        }
        return false;
    };

    const auto known_source = vertex_sources.find(config_hash);
    if (known_source != vertex_sources.end() && find_source(known_source->second)) {
        return shader;
    }

    auto source = GenerateVertexSource(pica.vs_setup, config, accurate_mul);
    if (!source) {
        constexpr u64 NoSource = 0;
        vertex_sources.insert_or_assign(config_hash, NoSource);
        vertex_shaders.emplace(NoSource, std::nullopt);
        return nullptr;
    }

    const u64 hash = HashSource(*source);
    disk_cache.AppendInput(ShaderDiskCache::Type::VertexInput, hash,
                           SerializeVertexInput(pica.vs_setup, config, accurate_mul));
    if (vertex_sources.insert_or_assign(config_hash, hash).second) {
        disk_cache.AppendVertexLink(config_hash, hash);
    }
    if (find_source(hash)) {
        return shader;
    }

    const std::string name = fmt::format("vs_{:016x}", hash);
    // CPU and GPU depth calculations aren't exactly identical, so compiling inline avoids
    // Z-fighting while taking longer.
    if (async_vertex_shaders) {
        pending_vertex_shaders.insert(hash);
        shader_worker->Enqueue(ShaderCompiler::Stage::Vertex, hash, std::move(*source), name);
        return nullptr;
    }
    return InstallShader(ShaderCompiler::Stage::Vertex, hash, hash,
                         ShaderCompiler::CompileSource(ShaderCompiler::Stage::Vertex, *source,
                                                       name));
}

const DkShader* RasterizerDeko3D::InstallShader(ShaderCompiler::Stage stage, u64 hash,
                                                u64 source_hash,
                                                const std::optional<std::vector<u8>>& dksh) {
    const bool vertex = stage == ShaderCompiler::Stage::Vertex;
    auto& shaders = vertex ? vertex_shaders : fragment_shaders;
    DkShader shader{};
    if (!dksh || !UploadShaderCode(*dksh, shader)) {
        shaders.emplace(hash, std::nullopt);
        return nullptr;
    }
    disk_cache.AppendShader(vertex ? ShaderDiskCache::Type::VertexShader
                                   : ShaderDiskCache::Type::FragmentShader,
                            hash, source_hash, *dksh);
    const auto result = shaders.insert_or_assign(hash, shader);
    return &*result.first->second;
}

const DkShader* RasterizerDeko3D::CollectShaders(
    const std::unordered_map<u64, std::optional<DkShader>>& wanted_map, u64 wanted_hash) {
    for (const auto& result : shader_worker->Collect()) {
        const bool vertex = result.stage == ShaderCompiler::Stage::Vertex;
        (vertex ? pending_vertex_shaders : pending_fragment_shaders).erase(result.hash);
        if (!result.dropped) {
            InstallShader(result.stage, result.hash, result.source_hash, result.dksh);
        }
    }
    const auto it = wanted_map.find(wanted_hash);
    return it != wanted_map.end() && it->second ? &*it->second : nullptr;
}

bool RasterizerDeko3D::SetupVertexArray() {
    MICROPROFILE_SCOPE(Deko3D_SetupVertexArray);
    const auto& vertex_attributes = regs.pipeline.vertex_attributes;
    const PAddr base_address = vertex_attributes.GetPhysicalBaseAddress();
    const u32 vs_input_index_min = vertex_info.vs_input_index_min;
    const u32 vertex_num = vertex_info.vs_input_index_max - vs_input_index_min + 1;

    accel_binding_count = 0;
    accel_enabled_attribs.fill(false);

    for (const auto& loader : vertex_attributes.attribute_loaders) {
        if (loader.component_count == 0 || loader.byte_count == 0) {
            continue;
        }
        if (accel_binding_count >= MaxVertexBindings - 1) {
            // Reserve the last binding for fixed/default attributes.
            break;
        }
        const u32 binding = accel_binding_count;

        u32 offset = 0;
        for (u32 comp = 0; comp < loader.component_count && comp < 12; ++comp) {
            const u32 attribute_index = loader.GetComponent(comp);
            if (attribute_index >= 12) {
                // 12..15 encode 4/8/12/16-byte paddings.
                offset = AlignUp(offset, 4u);
                offset += (attribute_index - 11) * 4;
                continue;
            }

            const u32 size = vertex_attributes.GetNumElements(attribute_index);
            if (size == 0) {
                continue;
            }
            offset = AlignUp(offset, vertex_attributes.GetElementSizeInBytes(attribute_index));

            const u32 input_reg = regs.vs.GetRegisterForAttribute(attribute_index);
            const auto format = vertex_attributes.GetFormat(attribute_index);

            accel_attribs[input_reg] =
                MakeAttrib(binding, offset, PicaToDk::VertexAttribSize(format, size),
                           PicaToDk::VertexAttribType(format));
            accel_enabled_attribs[input_reg] = true;
            offset += vertex_attributes.GetStride(attribute_index);
        }

        const PAddr data_addr =
            base_address + loader.data_offset + (vs_input_index_min * loader.byte_count);
        const u32 data_size = loader.byte_count * vertex_num;
        u32 buffer_offset = 0;
        const auto src_ref = memory.GetPhysicalRef(data_addr);
        if (!src_ref || src_ref.GetSize() < data_size) {
            return false;
        }
        accel_buffers[binding] = {loader.byte_count, 0};
        ++accel_binding_count;

        if (compaction.active) {
            const u32 stride = loader.byte_count;
            const u32 compacted_size = stride * compaction.unique_count;
            res_cache.FlushRegion(data_addr, data_size);
            u8* dst = MapStream(stream_buffer, compacted_size, 4, buffer_offset);
            if (dst == nullptr) {
                return false;
            }
            const u8* const src = src_ref.GetPtr();
            for (u32 slot = 0; slot < compaction.unique_count; ++slot) {
                std::memcpy(dst + slot * stride, src + compaction.sources[slot] * stride, stride);
            }
            accel_buffer_addrs[binding] = stream_buffer.gpu_addr + buffer_offset;
            accel_buffer_sizes[binding] = compacted_size;
            continue;
        }

        const u64 key = (u64{data_addr} << 32) | data_size;
        VertexCopy& copy = vertex_copies[(key * 0x9E3779B97F4A7C15ull) >> 56];
        const u64 hash = Common::ComputeHash64(src_ref.GetPtr(), data_size);
        if (copy.key == key && copy.epoch == vertex_epoch && copy.hash == hash &&
            !res_cache.MayHaveDirtyData(data_addr, data_size)) {
            static Common::HorizonProfiling::Counter reuses{"dk.vertex_reuses"};
            reuses.Add();
            buffer_offset = copy.offset;
        } else {
            res_cache.FlushRegion(data_addr, data_size);
            u8* dst = MapStream(stream_buffer, data_size, 4, buffer_offset);
            if (dst == nullptr) {
                return false;
            }
            std::memcpy(dst, src_ref.GetPtr(), data_size);
            copy = {key, vertex_epoch, buffer_offset,
                    Common::ComputeHash64(src_ref.GetPtr(), data_size)};
        }

        accel_buffer_addrs[binding] = stream_buffer.gpu_addr + buffer_offset;
        accel_buffer_sizes[binding] = data_size;
    }

    SetupFixedAttribs();
    return true;
}

void RasterizerDeko3D::SetupFixedAttribs() {
    const auto& vertex_attributes = regs.pipeline.vertex_attributes;
    const u32 binding = accel_binding_count;

    static constexpr Common::Vec4f default_attrib{0.f, 0.f, 0.f, 1.f};
    const u32 max_bytes = 16 * static_cast<u32>(sizeof(Common::Vec4f));
    u32 buffer_offset = 0;
    u8* base = MapStream(stream_buffer, max_bytes, sizeof(Common::Vec4f), buffer_offset);
    if (base == nullptr) {
        return;
    }
    std::memcpy(base, default_attrib.AsArray(), sizeof(Common::Vec4f));

    u32 offset = sizeof(Common::Vec4f);
    for (u32 i = 0; i < 16; ++i) {
        if (!vertex_attributes.IsDefaultAttribute(i)) {
            continue;
        }
        const u32 reg = regs.vs.GetRegisterForAttribute(i);
        if (accel_enabled_attribs[reg]) {
            continue;
        }
        const auto& attr = pica.input_default_attributes[i];
        const std::array data = {attr.x.ToFloat32(), attr.y.ToFloat32(), attr.z.ToFloat32(),
                                 attr.w.ToFloat32()};
        std::memcpy(base + offset, data.data(), sizeof(data));

        accel_attribs[reg] = MakeAttrib(binding, offset, DkVtxAttribSize_4x32, DkVtxAttribType_Float);
        accel_enabled_attribs[reg] = true;
        offset += static_cast<u32>(sizeof(data));
    }

    // Any attribute the shader might read but nothing provides reads the default value.
    for (u32 i = 0; i < 16; ++i) {
        if (!accel_enabled_attribs[i]) {
            accel_attribs[i] = MakeAttrib(binding, 0, DkVtxAttribSize_4x32, DkVtxAttribType_Float);
        }
    }
    stream_buffer.ring.Trim(buffer_offset, offset);

    accel_buffers[binding] = {offset, 1};
    accel_buffer_addrs[binding] = stream_buffer.gpu_addr + buffer_offset;
    accel_buffer_sizes[binding] = offset;
    ++accel_binding_count;
}

bool RasterizerDeko3D::SetupIndexArray() {
    const bool index_u16 = compaction.active || regs.pipeline.index_array.format != 0;
    const u32 index_size = index_u16 ? 2 : 1;
    const u32 bytes = regs.pipeline.num_vertices * index_size;

    const u8* src =
        compaction.active
            ? reinterpret_cast<const u8*>(compaction.indices.data())
            : memory.GetPhysicalPointer(
                  regs.pipeline.vertex_attributes.GetPhysicalBaseAddress() +
                  regs.pipeline.index_array.offset);
    if (src == nullptr) {
        return false;
    }

    u32 offset = 0;
    u8* dst = MapStream(stream_buffer, bytes, 4, offset);
    if (dst == nullptr) {
        return false;
    }
    std::memcpy(dst, src, bytes);

    accel_index_addr = stream_buffer.gpu_addr + offset;
    accel_index_format = index_u16 ? DkIdxFormat_Uint16 : DkIdxFormat_Uint8;
    return true;
}

bool RasterizerDeko3D::AccelerateDrawBatch(bool is_indexed) {
    if (!shaders_ok) {
        return false;
    }
    if (regs.pipeline.use_gs != Pica::PipelineRegs::UseGS::No) {
        return false;
    }
    accel_topology = PicaToDk::PrimitiveTopology(regs.pipeline.triangle_topology);

    vertex_info = AnalyzeVertexArray(is_indexed, 1);
    if (vertex_info.Invalid()) {
        return true;
    }

    accel_vsh = GetVertexShader();
    if (accel_vsh == nullptr) {
        return false;
    }
    BuildVertexCompaction(is_indexed, vertex_info);
    if (!SetupVertexArray()) {
        return false;
    }
    if (is_indexed) {
        if (!SetupIndexArray()) {
            return false;
        }
    }

    Draw(true, is_indexed);
    return true;
}

void RasterizerDeko3D::DrawTriangles() {
    if (vertex_batch.empty()) {
        return;
    }
    Draw(false, false);
    vertex_batch.clear();
}

void RasterizerDeko3D::UploadUniforms(bool accelerate) {
    MICROPROFILE_SCOPE(Deko3D_UploadUniforms);
    const bool sync_vs_pica = accelerate && pica.vs_setup.uniforms_dirty;
    if (!sync_vs_pica && !vs_data_dirty && !fs_data_dirty && !uniforms_stale) {
        return;
    }

    constexpr u32 VsPicaSize =
        AlignUp(sizeof(Pica::Shader::Generator::VSPicaUniformData), DK_UNIFORM_BUF_ALIGNMENT);
    constexpr u32 VsSize = AlignUp(sizeof(vs_data), DK_UNIFORM_BUF_ALIGNMENT);
    constexpr u32 FsSize = AlignUp(sizeof(fs_data), DK_UNIFORM_BUF_ALIGNMENT);

    u32 offset = 0;
    u8* const base = MapStream(uniform_buffer, VsPicaSize + VsSize + FsSize,
                               DK_UNIFORM_BUF_ALIGNMENT, offset);
    const bool all = std::exchange(uniforms_stale, false);
    u32 used = 0;

    if (vs_data_dirty || all) {
        std::memcpy(base + used, &vs_data, sizeof(vs_data));
        uniform_offsets[1] = offset + used;
        vs_data_addr = uniform_buffer.gpu_addr + offset + used;
        vs_data_dirty = false;
        used += VsSize;
    }
    if (fs_data_dirty || all) {
        std::memcpy(base + used, &fs_data, sizeof(fs_data));
        uniform_offsets[2] = offset + used;
        fs_data_addr = uniform_buffer.gpu_addr + offset + used;
        fs_data_dirty = false;
        used += FsSize;
    }
    if (sync_vs_pica || all) {
        Pica::Shader::Generator::VSPicaUniformData vs_pica;
        vs_pica.SetFromRegs(pica.vs_setup);
        std::memcpy(base + used, &vs_pica, sizeof(vs_pica));
        uniform_offsets[0] = offset + used;
        vs_pica_addr = uniform_buffer.gpu_addr + offset + used;
        pica.vs_setup.uniforms_dirty = false;
        used += VsPicaSize;
    }
    uniform_buffer.ring.Trim(offset, used);
}

void RasterizerDeko3D::Draw(bool accelerate, bool is_indexed) {
    if (!shaders_ok) {
        return;
    }
    if (scheduler.ShouldFlush()) {
        scheduler.Flush();
    }

    SyncDrawUniforms();
    SyncFixedState();
    SyncDepthRange();

    const bool shadow_rendering = regs.framebuffer.IsShadowRendering();
    const bool has_stencil = regs.framebuffer.HasStencil();

    const u32 color_mask = regs.framebuffer.framebuffer.allow_color_write != 0
                               ? (regs.framebuffer.output_merger.depth_color_mask >> 8) & 0xF
                               : 0;
    const bool write_color_fb = shadow_rendering || color_mask != 0;
    const bool write_depth_fb =
        regs.framebuffer.framebuffer.allow_depth_stencil_write != 0 &&
        regs.framebuffer.output_merger.depth_write_enable != 0;
    const bool using_color_fb =
        regs.framebuffer.framebuffer.GetColorBufferPhysicalAddress() != 0 && write_color_fb;
    const bool using_depth_fb =
        !shadow_rendering && regs.framebuffer.framebuffer.GetDepthBufferPhysicalAddress() != 0 &&
        (write_depth_fb || regs.framebuffer.output_merger.depth_test_enable != 0 ||
         (has_stencil && depth_stencil_state.stencilTestEnable));

    auto fb_helper = [&] {
        MICROPROFILE_SCOPE(Deko3D_Framebuffer);
        return res_cache.GetFramebufferSurfaces(using_color_fb, using_depth_fb);
    }();
    Framebuffer* framebuffer = fb_helper.Framebuffer();
    const bool has_color = framebuffer->HasAttachment(SurfaceType::Color);
    const bool has_depth = framebuffer->HasAttachment(SurfaceType::Depth);
    if (!has_color && !has_depth) {
        return;
    }

    const auto [scissor_x1, scissor_y2, scissor_x2, scissor_y1] = fb_helper.Scissor();
    if (fs_data.scissor_x1 != scissor_x1 || fs_data.scissor_x2 != scissor_x2 ||
        fs_data.scissor_y1 != scissor_y1 || fs_data.scissor_y2 != scissor_y2) {
        fs_data.scissor_x1 = scissor_x1;
        fs_data.scissor_x2 = scissor_x2;
        fs_data.scissor_y1 = scissor_y1;
        fs_data.scissor_y2 = scissor_y2;
        fs_data_dirty = true;
    }

    PrepareTextureUnits();
    if (shadow_rendering) {
        SetShadowImage(ShadowBufferImage, framebuffer->Image(SurfaceType::Color));
    }
    SyncAndUploadLUTs();
    SyncAndUploadLUTsLF();

    // A specialised fragment shader for this PICA state.
    const DkShader* fsh = GetFragmentShader();
    const bool use_uber = fsh == nullptr;
    if (use_uber) {
        fsh = &uber_fsh;
    }

    // The ubershader reads its configuration from the fs_config block. Specialised shaders bake it in.
    DkGpuAddr fs_config_addr = 0;
    if (use_uber) {
        // Unnormalized: the ubershader reads the TEV multipliers from the raw scale bits.
        const Pica::Shader::FSConfig fs_config{regs, false};
        FSConfigUniformData fs_config_data = BuildFSConfigUniform(fs_config);
        fs_config_data.depth_from_viewport = depth_from_viewport ? 1u : 0u;
        u32 offset = 0;
        u8* const ptr = MapStream(uniform_buffer,
                                  AlignUp(sizeof(fs_config_data), DK_UNIFORM_BUF_ALIGNMENT),
                                  DK_UNIFORM_BUF_ALIGNMENT, offset);
        std::memcpy(ptr, &fs_config_data, sizeof(fs_config_data));
        fs_config_addr = uniform_buffer.gpu_addr + offset;
    }
    UploadUniforms(accelerate);

    // Software vertex batch
    u32 vertex_count = 0;
    u32 vertex_bytes = 0;
    DkGpuAddr vertex_addr = 0;
    if (!accelerate) {
        vertex_count = static_cast<u32>(vertex_batch.size());
        vertex_bytes = vertex_count * sizeof(HardwareVertex);
        u32 vertex_offset = 0;
        u8* vertex_ptr =
            MapStream(stream_buffer, vertex_bytes, 16, vertex_offset);
        if (vertex_ptr == nullptr) {
            return;
        }
        std::memcpy(vertex_ptr, vertex_batch.data(), vertex_bytes);
        vertex_addr = stream_buffer.gpu_addr + vertex_offset;
    }

    const bool descriptors_written = UpdateTextureDescriptors();
    MICROPROFILE_SCOPE(Deko3D_Record);

    DkCmdBuf cb = scheduler.CmdBuf();
    scheduler.MarkWork(use_uber           ? GpuWork::UberDraw
                       : shadow_rendering ? GpuWork::ShadowDraw
                                          : GpuWork::Draw);
    if (bound_generation != scheduler.StateGeneration()) {
        bound_generation = scheduler.StateGeneration();
        InvalidateBoundState();
    }

    const DkImage* const color_image = has_color ? framebuffer->Image(SurfaceType::Color) : nullptr;
    const DkImage* const depth_image = has_depth ? framebuffer->Image(SurfaceType::Depth) : nullptr;
    const auto same_image = [](const std::optional<DkImage>& bound, const DkImage* image) {
        if (image == nullptr || !bound) {
            return image == nullptr && !bound;
        }
        return std::memcmp(&*bound, image, sizeof(DkImage)) == 0;
    };
    if ((bound_color || bound_depth) &&
        (!same_image(bound_color, color_image) || !same_image(bound_depth, depth_image))) {
        scheduler.Flush();
        bound_generation = scheduler.StateGeneration();
        InvalidateBoundState();
    }
    const bool after_transfer = runtime.ConsumeTransferDirty();
    if (after_transfer) {
        InvalidateBoundState();
    }

    u32 invalidate = descriptors_written ? DkInvalidateFlags_Descriptors : 0u;
    DkBarrier barrier = DkBarrier_None;

    if (!bound_state_valid || !same_image(bound_color, color_image) ||
        !same_image(bound_depth, depth_image)) {
        barrier = DkBarrier_Fragments;
        invalidate |= DkInvalidateFlags_Image;

        DkImageView color_view;
        DkImageView depth_view;
        const DkImageView* color_targets[1] = {nullptr};
        const DkImageView* depth_ptr = nullptr;
        if (has_color) {
            dkImageViewDefaults(&color_view, framebuffer->Image(SurfaceType::Color));
            color_targets[0] = &color_view;
        }
        if (has_depth) {
            dkImageViewDefaults(&depth_view, framebuffer->Image(SurfaceType::Depth));
            depth_ptr = &depth_view;
        }
        dkCmdBufBindRenderTargets(cb, color_targets, has_color ? 1 : 0, depth_ptr);
        bound_color = color_image ? std::optional<DkImage>{*color_image} : std::nullopt;
        bound_depth = depth_image ? std::optional<DkImage>{*depth_image} : std::nullopt;
    } else if (color_image != nullptr) {
        for (const auto& unit : texture_units) {
            if (unit.image == color_image) {
                barrier = DkBarrier_Fragments;
                invalidate |= DkInvalidateFlags_Image;
                break;
            }
        }
    }
    if (shadow_rendering != last_draw_shadow) {
        last_draw_shadow = shadow_rendering;
        barrier = DkBarrier_Fragments;
        invalidate |= DkInvalidateFlags_Image;
    }
    if (after_transfer) {
        barrier = DkBarrier_Full;
    }
    if (barrier != DkBarrier_None || invalidate != 0) {
        dkCmdBufBarrier(cb, barrier, invalidate);
    }

    const bool scissor_include = regs.rasterizer.scissor_test.mode == ScissorMode::Include;
    const auto set_placement = [&](const VideoCore::ViewportPlacement& placement) {
        const auto& viewport_info = placement.viewport;
        const DkViewport viewport = {static_cast<float>(viewport_info.x),
                                     static_cast<float>(viewport_info.y),
                                     static_cast<float>(viewport_info.width),
                                     static_cast<float>(viewport_info.height),
                                     viewport_near,
                                     viewport_far};
        s32 left = static_cast<s32>(placement.draw_rect.left);
        s32 bottom = static_cast<s32>(placement.draw_rect.bottom);
        s32 right = static_cast<s32>(placement.draw_rect.right);
        s32 top = static_cast<s32>(placement.draw_rect.top);
        if (scissor_include) {
            left = std::max(left, scissor_x1);
            bottom = std::max(bottom, scissor_y1);
            right = std::min(right, scissor_x2);
            top = std::min(top, scissor_y2);
        }
        if (right <= left || top <= bottom) {
            return false;
        }
        const DkScissor scissor_rect = {static_cast<u32>(left), static_cast<u32>(bottom),
                                        static_cast<u32>(right - left),
                                        static_cast<u32>(top - bottom)};
        dkCmdBufSetViewports(cb, 0, &viewport, 1);
        dkCmdBufSetScissors(cb, 0, &scissor_rect, 1);
        return true;
    };

    const bool rebind = !bound_state_valid;
    if (rebind) {
        SetClipSpaceYDown(cb);
        dkCmdBufBindImageDescriptorSet(cb, image_descriptor_set, NumImageDescriptors);
        dkCmdBufBindSamplerDescriptorSet(cb, sampler_descriptor_set, NumSamplerDescriptors);
    }
    const auto bind_if_changed = [rebind](auto& bound, const auto& state, auto&& bind) {
        if (rebind || std::memcmp(&bound, &state, sizeof(state)) != 0) {
            bound = state;
            bind();
        }
    };
    bind_if_changed(bound_rasterizer_state, rasterizer_state,
                    [&] { dkCmdBufBindRasterizerState(cb, &rasterizer_state); });
    bind_if_changed(bound_color_state, color_state,
                    [&] { dkCmdBufBindColorState(cb, &color_state); });
    bind_if_changed(bound_color_write_state, color_write_state,
                    [&] { dkCmdBufBindColorWriteState(cb, &color_write_state); });
    bind_if_changed(bound_blend_state, blend_state,
                    [&] { dkCmdBufBindBlendStates(cb, 0, &blend_state, 1); });
    bind_if_changed(bound_depth_stencil_state, depth_stencil_state,
                    [&] { dkCmdBufBindDepthStencilState(cb, &depth_stencil_state); });
    const u32 stencil = stencil_write_mask | (stencil_reference << 8) |
                        (static_cast<u32>(stencil_compare_mask) << 16);
    if (rebind || stencil != bound_stencil) {
        bound_stencil = stencil;
        dkCmdBufSetStencil(cb, DkFace_FrontAndBack, stencil_write_mask, stencil_reference,
                           stencil_compare_mask);
    }
    if (rebind || blend_color != bound_blend_color) {
        bound_blend_color = blend_color;
        const Common::Vec4f blend_rgba = PicaToDk::ColorRGBA8(blend_color);
        dkCmdBufSetBlendConst(cb, blend_rgba.r(), blend_rgba.g(), blend_rgba.b(), blend_rgba.a());
    }

    const DkShader* vsh = accelerate ? accel_vsh : &uber_vsh;
    if (rebind || vsh != bound_vsh || fsh != bound_fsh) {
        const DkShader* shaders[2] = {vsh, fsh};
        dkCmdBufBindShaders(cb, DkStageFlag_GraphicsMask, shaders, 2);
        bound_vsh = vsh;
        bound_fsh = fsh;
    }

    dkCmdBufBindUniformBuffer(cb, DkStage_Vertex, 1, vs_data_addr,
                              AlignUp(sizeof(vs_data), DK_UNIFORM_BUF_ALIGNMENT));
    if (accelerate) {
        dkCmdBufBindUniformBuffer(
            cb, DkStage_Vertex, 0, vs_pica_addr,
            AlignUp(sizeof(Pica::Shader::Generator::VSPicaUniformData), DK_UNIFORM_BUF_ALIGNMENT));
    }
    if (use_uber) {
        dkCmdBufBindUniformBuffer(cb, DkStage_Fragment, 0, fs_config_addr,
                                  AlignUp(sizeof(FSConfigUniformData), DK_UNIFORM_BUF_ALIGNMENT));
    }
    dkCmdBufBindUniformBuffer(cb, DkStage_Fragment, 2, fs_data_addr,
                              AlignUp(sizeof(fs_data), DK_UNIFORM_BUF_ALIGNMENT));

    const DkResHandle handle0 =
        dkMakeTextureHandle(unit_bindings[0].image_slot, unit_bindings[0].sampler_slot);
    const bool tex0_cube = texture_units[0].image != nullptr &&
                           regs.texturing.texture0.type ==
                               Pica::TexturingRegs::TextureConfig::TextureCube;
    // Specialised shaders read the custom normal map where the ubershader has its cube.
    // Cube
    const DkResHandle handle6 =
        !use_uber && UsesCustomNormal()
            ? dkMakeTextureHandle(unit_bindings[NormalMapBinding].image_slot,
                                  unit_bindings[NormalMapBinding].sampler_slot)
        : tex0_cube ? handle0
                    : dkMakeTextureHandle(NullCubeImageSlot, GenericSampler);
    const std::array<DkResHandle, 7> handles = {
        handle0,
        dkMakeTextureHandle(unit_bindings[1].image_slot, unit_bindings[1].sampler_slot),
        dkMakeTextureHandle(unit_bindings[2].image_slot, unit_bindings[2].sampler_slot),
        dkMakeTextureHandle(LutLfImageSlot, GenericSampler),
        dkMakeTextureHandle(LutRgImageSlot, GenericSampler),
        dkMakeTextureHandle(LutRgbaImageSlot, GenericSampler),
        handle6,
    };
    dkCmdBufBindTextures(cb, DkStage_Fragment, 0, handles.data(), handles.size());
    if (shadow_images[0] != nullptr || shadow_rendering) {
        std::array<DkResHandle, NumShadowImages> image_handles;
        for (u32 i = 0; i < NumShadowImages; ++i) {
            image_handles[i] =
                dkMakeImageHandle(unit_bindings[texture_units.size() + i].image_slot);
        }
        dkCmdBufBindImages(cb, DkStage_Fragment, 0, image_handles.data(), NumShadowImages);
    }

    if (accelerate) {
        std::array<DkBufExtents, MaxVertexBindings> extents{};
        for (u32 i = 0; i < accel_binding_count; ++i) {
            extents[i] = {accel_buffer_addrs[i], accel_buffer_sizes[i]};
        }
        dkCmdBufBindVtxAttribState(cb, accel_attribs.data(), accel_attribs.size());
        dkCmdBufBindVtxBufferState(cb, accel_buffers.data(), accel_binding_count);
        dkCmdBufBindVtxBuffers(cb, 0, extents.data(), accel_binding_count);
        if (is_indexed) {
            dkCmdBufBindIdxBuffer(cb, accel_index_format, accel_index_addr);
        }
        for (const auto& placement : fb_helper.Placements()) {
            if (!set_placement(placement)) {
                continue;
            }
            if (is_indexed) {
                const s32 vertex_offset =
                    compaction.active ? 0 : -static_cast<s32>(vertex_info.vs_input_index_min);
                dkCmdBufDrawIndexed(cb, accel_topology, regs.pipeline.num_vertices, 1, 0,
                                    vertex_offset, 0);
            } else {
                dkCmdBufDraw(cb, accel_topology, regs.pipeline.num_vertices, 1, 0, 0);
            }
        }
    } else {
        static constexpr std::array<std::pair<u32, u32>, 8> attrib_layout = {{
            {offsetof(HardwareVertex, position), 4},   {offsetof(HardwareVertex, color), 4},
            {offsetof(HardwareVertex, tex_coord0), 2}, {offsetof(HardwareVertex, tex_coord1), 2},
            {offsetof(HardwareVertex, tex_coord2), 2}, {offsetof(HardwareVertex, tex_coord0_w), 1},
            {offsetof(HardwareVertex, normquat), 4},   {offsetof(HardwareVertex, view), 3},
        }};
        std::array<DkVtxAttribState, 8> attribs{};
        for (u32 i = 0; i < attribs.size(); ++i) {
            attribs[i] = MakeAttrib(0, attrib_layout[i].first, AttribSize(attrib_layout[i].second),
                                    DkVtxAttribType_Float);
        }
        const DkVtxBufferState buffer_state = {sizeof(HardwareVertex), 0};
        dkCmdBufBindVtxAttribState(cb, attribs.data(), attribs.size());
        dkCmdBufBindVtxBufferState(cb, &buffer_state, 1);
        dkCmdBufBindVtxBuffer(cb, 0, vertex_addr, vertex_bytes);
        for (const auto& placement : fb_helper.Placements()) {
            if (set_placement(placement)) {
                dkCmdBufDraw(cb, DkPrimitive_Triangles, vertex_count, 1, 0, 0);
            }
        }
    }
    bound_state_valid = true;
    runtime.MarkRenderPending();

    stream_buffer.ring.Retire();
    uniform_buffer.ring.Retire();
    texture_buffer.ring.Retire();
    texture_lf_buffer.ring.Retire();
    image_slot_ring.Retire();
    TouchPersistentData();
    if (list_tick != scheduler.CurrentTick()) {
        list_tick = scheduler.CurrentTick();
        draws_in_list = 0;
    }
    static Common::HorizonProfiling::Counter draws{"dk.draws"};
    draws.Add();
    if (++draws_in_list >= MaxDrawsPerList) {
        scheduler.Flush();
    }
}

bool RasterizerDeko3D::AccelerateDisplay(const Pica::FramebufferConfig& config,
                                         PAddr framebuffer_addr, DisplaySource& out) {
    if (framebuffer_addr == 0) [[unlikely]] {
        return false;
    }
    const u32 pixel_stride = config.stride / Pica::BytesPerPixel(config.color_format);

    VideoCore::SurfaceParams params;
    params.addr = framebuffer_addr;
    params.width = std::min(config.width.Value(), pixel_stride);
    params.height = config.height;
    params.stride = pixel_stride;
    params.is_tiled = false;
    params.pixel_format = VideoCore::PixelFormatFromGPUPixelFormat(config.color_format);
    params.UpdateParams();

    const auto [surface_id, rect] =
        res_cache.GetSurfaceSubRect(params, VideoCore::ScaleMatch::Ignore, true);
    if (!surface_id) {
        return false;
    }
    const Surface& surface = res_cache.GetSurface(surface_id);
    if (surface.Image() == nullptr) {
        return false;
    }
    const float width = static_cast<float>(surface.GetScaledWidth());
    const float height = static_cast<float>(surface.GetScaledHeight());
    out.descriptor = surface.SampleDescriptor();
    out.u_top = static_cast<float>(rect.right) / width;
    out.u_bottom = static_cast<float>(rect.left) / width;
    out.v_left = static_cast<float>(rect.bottom) / height;
    out.v_right = static_cast<float>(rect.top) / height;
    return true;
}

void RasterizerDeko3D::FlushAll() {
    res_cache.FlushAll();
}

void RasterizerDeko3D::FlushRegion(PAddr addr, u32 size) {
    res_cache.FlushRegion(addr, size);
}

bool RasterizerDeko3D::MayHaveDirtyData(PAddr addr, u32 size) const {
    return res_cache.MayHaveDirtyData(addr, size);
}

void RasterizerDeko3D::InvalidateRegion(PAddr addr, u32 size) {
    res_cache.InvalidateRegion(addr, size);
}

void RasterizerDeko3D::FlushAndInvalidateRegion(PAddr addr, u32 size) {
    res_cache.FlushRegion(addr, size);
    res_cache.InvalidateRegion(addr, size);
}

void RasterizerDeko3D::ClearAll(bool flush) {
    res_cache.ClearAll(flush);
}

} // namespace Deko3D
