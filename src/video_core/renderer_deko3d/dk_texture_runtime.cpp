// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include "common/deko3d_name.h"
#include "common/assert.h"
#include "common/horizon_profiling.h"
#include "common/logging/log.h"
#include "video_core/custom_textures/custom_format.h"
#include "video_core/custom_textures/material.h"
#include "video_core/rasterizer_cache/sampler_params.h"
#include "video_core/renderer_deko3d/dk_shader_compiler.h"
#include "video_core/renderer_deko3d/dk_texture_runtime.h"

namespace Deko3D {

using VideoCore::PixelFormat;
using VideoCore::SurfaceType;

namespace {

// Initial size of each staging stream.
// This grows on demand if needed.
constexpr u32 InitialStagingSize = 8 * 1024 * 1024;
// Alignment of each staging sub-allocation handed to the copy engine.
constexpr u32 StagingAlignment = 64;

// Render target and 2D egine usage so every cached image can be cleared.
constexpr u32 DefaultImageFlags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;

// RGBA8 allows load/store, so shadow buffers and shadow textures can be accessed as r32ui.
constexpr FormatTuple DEFAULT_TUPLE = {DkImageFormat_RGBA8_Unorm,
                                       DefaultImageFlags | DkImageFlags_UsageLoadStore};

// Indexed by VideoCore::PixelFormat for the colour (0-4) and texture (5-13) ranges. The texture
// formats are all decoded to RGBA8 by the rasterizer cache before upload. Maxwell names packed
// formats MSB first so the 3DS's RGB565 is now BGR565.
constexpr std::array<FormatTuple, 14> COLOR_TUPLES = {{
    DEFAULT_TUPLE,                                   // RGBA8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // RGB8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // RGB5A1
    {DkImageFormat_BGR565_Unorm, DefaultImageFlags}, // RGB565
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // RGBA4
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // IA8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // RG8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // I8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // A8
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // IA4
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // I4
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // A4
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // ETC1
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags},  // ETC1A4
}};

// Indexed by (PixelFormat - D16). The hole at index 1 is the gap between D16 (14) and D24 (16).
constexpr std::array<FormatTuple, 4> DEPTH_TUPLES = {{
    {DkImageFormat_Z16, DefaultImageFlags},   // D16
    {DkImageFormat_None, 0},                  // (unused)
    {DkImageFormat_ZF32, DefaultImageFlags},  // D24
    {DkImageFormat_Z24S8, DefaultImageFlags}, // D24S8
}};

constexpr std::array<FormatTuple, 8> CUSTOM_TUPLES = {{
    {DkImageFormat_RGBA8_Unorm, DefaultImageFlags}, // RGBA8
    {DkImageFormat_RGBA_BC1, 0},                    // BC1
    {DkImageFormat_RGBA_BC3, 0},                    // BC3
    {DkImageFormat_RG_BC5_Unorm, 0},                // BC5
    {DkImageFormat_RGBA_BC7_Unorm, 0},              // BC7
    {DkImageFormat_RGBA_ASTC_4x4, 0},               // ASTC4
    {DkImageFormat_RGBA_ASTC_6x6, 0},               // ASTC6
    {DkImageFormat_RGBA_ASTC_8x6, 0},               // ASTC8
}};

struct BlockInfo {
    u32 width;
    u32 height;
    u32 bytes;
};

// Indexed like CUSTOM_TUPLES.
constexpr std::array<BlockInfo, 8> CUSTOM_BLOCKS = {{
    {1, 1, 4},
    {4, 4, 8},
    {4, 4, 16},
    {4, 4, 16},
    {4, 4, 16},
    {4, 4, 16},
    {6, 6, 16},
    {8, 6, 16},
}};

constexpr bool IsColorType(SurfaceType type) {
    return type == SurfaceType::Color || type == SurfaceType::Texture || type == SurfaceType::Fill;
}

u32 BlockHeight(DkImageFormat format) {
    switch (format) {
    case DkImageFormat_RGBA_BC1:
    case DkImageFormat_RGBA_BC3:
    case DkImageFormat_RG_BC5_Unorm:
    case DkImageFormat_RGBA_BC7_Unorm:
    case DkImageFormat_RGBA_ASTC_4x4:
        return 4;
    case DkImageFormat_RGBA_ASTC_6x6:
    case DkImageFormat_RGBA_ASTC_8x6:
        return 6;
    default:
        return 1;
    }
}

// deko3d picks TwoGobs for images 6-8 block rows tall. The sampler shrinks that to one GOB, but the
// copy engine only does at mip > 0. You can see the potential issue here.
DkTileSize PickTileSize(u32 rows) {
    const u32 gobs = (rows + rows / 2 + 7) / 8;
    u32 tile = gobs >= 16 ? 4 : gobs >= 8 ? 3 : gobs >= 4 ? 2 : gobs >= 2 ? 1 : 0;
    while (tile != 0 && rows <= (8u << (tile - 1))) {
        --tile;
    }
    return static_cast<DkTileSize>(tile);
}

DkImageLayout MakeLayout(DkDevice device, const FormatTuple& tuple, u32 width, u32 height,
                         u32 levels, bool cube = false) {
    DkImageLayoutMaker maker;
    dkImageLayoutMakerDefaults(&maker, device);
    if (cube) {
        maker.type = DkImageType_Cubemap;
    }
    maker.flags = tuple.usage_flags | DkImageFlags_CustomTileSize;
    const u32 block_height = BlockHeight(tuple.format);
    maker.tileSize = PickTileSize((height + block_height - 1) / block_height);
    maker.format = tuple.format;
    maker.dimensions[0] = width;
    maker.dimensions[1] = height;
    maker.mipLevels = levels;

    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &maker);
    return layout;
}

DkImageRect MakeRect(const Common::Rectangle<u32>& rect, u32 layer = 0) {
    return DkImageRect{std::min(rect.left, rect.right), std::min(rect.bottom, rect.top), layer,
                       rect.GetWidth(), rect.GetHeight(), 1};
}

u32 BlitFlags(const VideoCore::TextureBlit& blit, bool linear) {
    const bool flip_x = (blit.src_rect.left > blit.src_rect.right) !=
                        (blit.dst_rect.left > blit.dst_rect.right);
    const bool flip_y = (blit.src_rect.bottom > blit.src_rect.top) !=
                        (blit.dst_rect.bottom > blit.dst_rect.top);
    return (linear ? DkBlitFlag_FilterLinear : DkBlitFlag_FilterNearest) |
           (flip_x ? DkBlitFlag_FlipX : 0u) | (flip_y ? DkBlitFlag_FlipY : 0u);
}

DkFilter ToDkFilter(Pica::TexturingRegs::TextureConfig::TextureFilter filter) {
    using TextureFilter = Pica::TexturingRegs::TextureConfig::TextureFilter;
    return filter == TextureFilter::Nearest ? DkFilter_Nearest : DkFilter_Linear;
}

DkMipFilter ToDkMipFilter(Pica::TexturingRegs::TextureConfig::TextureFilter filter) {
    using TextureFilter = Pica::TexturingRegs::TextureConfig::TextureFilter;
    return filter == TextureFilter::Nearest ? DkMipFilter_Nearest : DkMipFilter_Linear;
}

DkWrapMode ToDkWrapMode(Pica::TexturingRegs::TextureConfig::WrapMode wrap) {
    using WrapMode = Pica::TexturingRegs::TextureConfig::WrapMode;
    switch (wrap) {
    case WrapMode::ClampToEdge:
    case WrapMode::ClampToEdge2:
        return DkWrapMode_ClampToEdge;
    case WrapMode::ClampToBorder:
    case WrapMode::ClampToBorder2:
        return DkWrapMode_ClampToBorder;
    case WrapMode::Repeat:
    case WrapMode::Repeat2:
    case WrapMode::Repeat3:
        return DkWrapMode_Repeat;
    case WrapMode::MirroredRepeat:
        return DkWrapMode_MirroredRepeat;
    default:
        return DkWrapMode_ClampToEdge;
    }
}

constexpr std::string_view ReinterpretVertexSource = R"(#version 460
void main() {
    const vec2 pos = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr std::string_view D24S8ToRGBA8Source = R"(#version 460
layout (location = 0) out vec4 frag_color;
layout (binding = 0) uniform sampler2D depth;
layout (binding = 1) uniform usampler2D stencil;
layout (binding = 0, std140) uniform ReinterpretInfo {
    ivec2 src_delta;
};
void main() {
    const ivec2 coord = ivec2(gl_FragCoord.xy) + src_delta;
    const uint depth_val = uint(texelFetch(depth, coord, 0).x * (exp2(32.0) - 1.0));
    const uint stencil_val = texelFetch(stencil, coord, 0).x;
    const uvec4 components =
        uvec4(stencil_val, (uvec3(depth_val) >> uvec3(24u, 16u, 8u)) & 0xFFu);
    frag_color = vec4(components) / (exp2(8.0) - 1.0);
}
)";

constexpr std::string_view Color16Source = R"(#version 460
layout (location = 0) out vec4 frag_color;
layout (binding = 0) uniform sampler2D source;
layout (binding = 0, std140) uniform ReinterpretInfo {
    ivec2 src_delta;
    int src_format;
    int dst_format;
};
const int RGB5A1 = 2;
const int RGB565 = 3;
uint Pack(vec4 color) {
    const uvec4 c = uvec4(round(color * 255.0));
    if (src_format == RGB5A1) {
        return ((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | (c.a >> 7);
    }
    if (src_format == RGB565) {
        return ((c.r >> 3) << 11) | ((c.g >> 2) << 5) | (c.b >> 3);
    }
    return ((c.r >> 4) << 12) | ((c.g >> 4) << 8) | ((c.b >> 4) << 4) | (c.a >> 4);
}
vec4 Unpack(uint p) {
    if (dst_format == RGB5A1) {
        return vec4((uvec4(p) >> uvec4(11, 6, 1, 0)) & uvec4(31, 31, 31, 1)) / vec4(31, 31, 31, 1);
    }
    if (dst_format == RGB565) {
        return vec4(vec3((uvec3(p) >> uvec3(11, 5, 0)) & uvec3(31, 63, 31)) / vec3(31, 63, 31), 1.0);
    }
    return vec4((uvec4(p) >> uvec4(12, 8, 4, 0)) & 15u) / 15.0;
}
void main() {
    frag_color = Unpack(Pack(texelFetch(source, ivec2(gl_FragCoord.xy) + src_delta, 0)));
}
)";

constexpr std::string_view AliasSource = R"(#version 460
layout (location = 0) out vec4 frag_color;
layout (binding = 0) uniform sampler2D source;
layout (binding = 0, std140) uniform AliasInfo {
    ivec2 src_delta;
    int src_format;
    int dst_format;
    int dst_minus_src;
    int src_stride;
    int src_height;
    int dst_stride;
    int dst_height;
    int scale;
    int window_begin;
    int window_end;
};
const int RGBA8 = 0;
const int RGB8 = 1;
const int RGB5A1 = 2;
const int RGB565 = 3;
int Bpp(int format) {
    return format == RGBA8 ? 4 : (format == RGB8 ? 3 : 2);
}
int Morton(ivec2 p) {
    return (p.x & 1) | ((p.y & 1) << 1) | ((p.x & 2) << 1) | ((p.y & 2) << 2) | ((p.x & 4) << 2) |
           ((p.y & 4) << 3);
}
ivec2 Demorton(int m) {
    return ivec2((m & 1) | ((m >> 1) & 2) | ((m >> 2) & 4),
                 ((m >> 1) & 1) | ((m >> 2) & 2) | ((m >> 3) & 4));
}
uint Encode(vec4 color) {
    const uvec4 c = uvec4(round(clamp(color, 0.0, 1.0) * 255.0));
    if (src_format == RGBA8) {
        return (c.r << 24) | (c.g << 16) | (c.b << 8) | c.a;
    }
    if (src_format == RGB8) {
        return (c.r << 16) | (c.g << 8) | c.b;
    }
    if (src_format == RGB5A1) {
        return ((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | (c.a >> 7);
    }
    if (src_format == RGB565) {
        return ((c.r >> 3) << 11) | ((c.g >> 2) << 5) | (c.b >> 3);
    }
    return ((c.r >> 4) << 12) | ((c.g >> 4) << 8) | ((c.b >> 4) << 4) | (c.a >> 4);
}
vec4 Decode(uint p) {
    if (dst_format == RGBA8) {
        return vec4((uvec4(p) >> uvec4(24, 16, 8, 0)) & 255u) / 255.0;
    }
    if (dst_format == RGB8) {
        return vec4(vec3((uvec3(p) >> uvec3(16, 8, 0)) & 255u) / 255.0, 1.0);
    }
    if (dst_format == RGB5A1) {
        return vec4((uvec4(p) >> uvec4(11, 6, 1, 0)) & uvec4(31, 31, 31, 1)) / vec4(31, 31, 31, 1);
    }
    if (dst_format == RGB565) {
        return vec4(vec3((uvec3(p) >> uvec3(11, 5, 0)) & uvec3(31, 63, 31)) / vec3(31, 63, 31), 1.0);
    }
    return vec4((uvec4(p) >> uvec4(12, 8, 4, 0)) & 15u) / 15.0;
}
// Integer divide who?
int Div(int a, int d) {
    int q = int(float(a) / float(d));
    q -= int(q * d > a);
    q += int((q + 1) * d <= a);
    return q;
}
void main() {
    const ivec2 p = ivec2(gl_FragCoord.xy);
    const ivec2 n = ivec2(Div(p.x, scale), Div(p.y, scale));
    const ivec2 sub = p - n * scale;
    const int mem_y = dst_height - 1 - n.y;
    const int dst_bpp = Bpp(dst_format);
    const int src_bpp = Bpp(src_format);
    const int src_tiles_per_row = src_stride >> 3;
    const int tile = (mem_y >> 3) * (dst_stride >> 3) + (n.x >> 3);
    const int dst_offset = (tile * 64 + Morton(ivec2(n.x, mem_y) & 7)) * dst_bpp;
    if (dst_offset < window_begin || dst_offset >= window_end) {
        discard;
    }
    const int base = dst_offset + dst_minus_src;
    uint value = 0u;
    int fetched = -1;
    uint source_value = 0u;
    for (int i = 0; i < dst_bpp; ++i) {
        const int pixel = Div(base + i, src_bpp);
        if (pixel != fetched) {
            const int src_tile = pixel >> 6;
            const int tile_y = Div(src_tile, src_tiles_per_row);
            const ivec2 pos = ivec2(src_tile - tile_y * src_tiles_per_row, tile_y) * 8 +
                              Demorton(pixel & 63);
            const ivec2 coord = ivec2(pos.x, src_height - 1 - pos.y) * scale + sub;
            source_value = Encode(texelFetch(source, coord, 0));
            fetched = pixel;
        }
        const int byte_index = base + i - pixel * src_bpp;
        value |= ((source_value >> (8 * byte_index)) & 255u) << (8 * i);
    }
    frag_color = Decode(value);
}
)";

bool IsColor16(PixelFormat format) {
    return format == PixelFormat::RGB5A1 || format == PixelFormat::RGB565 ||
           format == PixelFormat::RGBA4;
}

constexpr u32 ReinterpretDataSize = 64 * 1024;
constexpr u32 ReinterpretRingBase = DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 ReinterpretSlotSize = 2 * DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 ReinterpretDescriptorOffset = DK_UNIFORM_BUF_ALIGNMENT;

} // Anonymous namespace

TextureRuntime::TextureRuntime(DkDevice device_, DkQueue queue_)
    : device{device_}, queue{queue_}, scheduler{std::make_unique<Scheduler>(device_, queue_)} {
    image_pool =
        std::make_unique<MemoryPool>(device, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    data_pool = std::make_unique<MemoryPool>(
        device, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);

    upload_buffer.cpu_cached = true;
    CreateStaging(upload_buffer, InitialStagingSize);
    download_buffer.cpu_cached = true;
    CreateStaging(download_buffer, InitialStagingSize);
    filterer = std::make_unique<TextureFilterer>(*this);
}

TextureRuntime::~TextureRuntime() {
    scheduler->Finish();
    filterer.reset();
    if (upload_buffer.memblock != nullptr) {
        dkMemBlockDestroy(upload_buffer.memblock);
    }
    if (download_buffer.memblock != nullptr) {
        dkMemBlockDestroy(download_buffer.memblock);
    }
    if (reinterpret.data != nullptr) {
        dkMemBlockDestroy(reinterpret.data);
    }
    if (reinterpret.code != nullptr) {
        dkMemBlockDestroy(reinterpret.code);
    }
}

void TextureRuntime::CreateStaging(StagingBuffer& buffer, u32 size) {
    size = AlignUp(size, DK_MEMBLOCK_ALIGNMENT);

    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device, size);
    maker.flags = (buffer.cpu_cached ? DkMemBlockFlags_CpuCached : DkMemBlockFlags_CpuUncached) |
                  DkMemBlockFlags_GpuCached;
    buffer.memblock = dkMemBlockCreate(&maker);
    buffer.cpu_addr = static_cast<u8*>(dkMemBlockGetCpuAddr(buffer.memblock));
    buffer.gpu_addr = dkMemBlockGetGpuAddr(buffer.memblock);
    buffer.size = size;
    buffer.ring.Init(*scheduler, size);
}

void TextureRuntime::EnsureStaging(StagingBuffer& buffer, u32 size) {
    if (size <= buffer.size) {
        return;
    }
    scheduler->Finish();
    if (buffer.memblock != nullptr) {
        dkMemBlockDestroy(buffer.memblock);
    }
    CreateStaging(buffer, std::max(size, buffer.size * 2));
}

DkCmdBuf TextureRuntime::TransferBegin(GpuWork work) {
    DkCmdBuf cmdbuf = scheduler->CmdBuf();
    scheduler->MarkWork(work);
    if (std::exchange(render_pending, false)) {
        dkCmdBufBarrier(cmdbuf, DkBarrier_Primitives, 0);
    }
    return cmdbuf;
}

void TextureRuntime::TransferEnd() {
    constexpr u32 ThreedNop = 0x80000040;
    dkCmdBufReplayCmds(scheduler->CmdBuf(), &ThreedNop, 1);
    transfer_dirty = true;
    upload_buffer.ring.Retire();
    if (scheduler->ShouldFlush()) {
        scheduler->Flush();
    }
}

void TextureRuntime::FlushAndWait() {
    const u64 tick = scheduler->CurrentTick();
    scheduler->Flush(true);
    scheduler->Wait(tick);
}

void TextureRuntime::Finish() {
    scheduler->Finish();
}

bool TextureRuntime::NeedsConversion(const Surface& surface) const {
    switch (surface.pixel_format) {
    case PixelFormat::RGBA8:
    case PixelFormat::RGB8:
    case PixelFormat::RGB5A1:
    case PixelFormat::RGBA4:
    case PixelFormat::D24:
        return true;
    default:
        return false;
    }
}

VideoCore::StagingData TextureRuntime::FindStaging(u32 size, bool upload) {
    StagingBuffer& buffer = upload ? upload_buffer : download_buffer;
    EnsureStaging(buffer, size);
    const u32 offset = buffer.ring.Allocate(size, StagingAlignment);

    return VideoCore::StagingData{
        .size = size,
        .offset = offset,
        .mapped = std::span{buffer.cpu_addr + offset, size},
    };
}

const FormatTuple& TextureRuntime::GetFormatTuple(PixelFormat pixel_format) const {
    if (pixel_format == PixelFormat::Invalid) {
        return DEFAULT_TUPLE;
    }

    const SurfaceType type = GetFormatType(pixel_format);
    const std::size_t index = static_cast<std::size_t>(pixel_format);

    if (type == SurfaceType::Color || type == SurfaceType::Texture) {
        ASSERT(index < COLOR_TUPLES.size());
        return COLOR_TUPLES[index];
    }
    if (type == SurfaceType::Depth || type == SurfaceType::DepthStencil) {
        const std::size_t depth_index = index - static_cast<std::size_t>(PixelFormat::D16);
        ASSERT(depth_index < DEPTH_TUPLES.size());
        return DEPTH_TUPLES[depth_index];
    }
    return DEFAULT_TUPLE;
}

const FormatTuple& TextureRuntime::GetFormatTuple(VideoCore::CustomPixelFormat pixel_format) const {
    const std::size_t index = static_cast<std::size_t>(pixel_format);
    if (index >= CUSTOM_TUPLES.size()) {
        return DEFAULT_TUPLE;
    }
    return CUSTOM_TUPLES[index];
}

bool TextureRuntime::Reinterpret(Surface& source, Surface& dest,
                                 const VideoCore::TextureCopy& copy) {
    if (source.pixel_format == dest.pixel_format) {
        return CopyTextures(source, dest, copy);
    }
    if (source.pixel_format == PixelFormat::D24S8 && dest.pixel_format == PixelFormat::RGBA8) {
        return ConvertD24S8ToRGBA8(source, dest, copy);
    }
    if (IsColor16(source.pixel_format) && IsColor16(dest.pixel_format)) {
        return ConvertColor16(source, dest, copy);
    }
    LOG_WARNING(Render, DEKO3D_NAME ": unimplemented reinterpretation {} -> {}",
                VideoCore::PixelFormatAsString(source.pixel_format),
                VideoCore::PixelFormatAsString(dest.pixel_format));
    return false;
}

bool TextureRuntime::CreateReinterpretResources() {
    reinterpret.attempted = true;

    const auto vertex = ShaderCompiler::CompileShader(ShaderCompiler::Stage::Vertex,
                                                      ReinterpretVertexSource, "reinterpret_vsh");
    const auto d24s8 = ShaderCompiler::CompileShader(ShaderCompiler::Stage::Fragment,
                                                     D24S8ToRGBA8Source, "d24s8_to_rgba8_fsh");
    const auto color16 = ShaderCompiler::CompileShader(ShaderCompiler::Stage::Fragment,
                                                       Color16Source, "color16_fsh");
    const auto alias =
        ShaderCompiler::CompileShader(ShaderCompiler::Stage::Fragment, AliasSource, "alias_fsh");
    if (!vertex || !d24s8 || !color16 || !alias) {
        return false;
    }

    const u32 d24s8_offset = AlignUp(static_cast<u32>(vertex->size()), DK_SHADER_CODE_ALIGNMENT);
    const u32 color16_offset =
        AlignUp(d24s8_offset + static_cast<u32>(d24s8->size()), DK_SHADER_CODE_ALIGNMENT);
    const u32 alias_offset =
        AlignUp(color16_offset + static_cast<u32>(color16->size()), DK_SHADER_CODE_ALIGNMENT);
    const u32 code_size = alias_offset + static_cast<u32>(alias->size());
    DkMemBlockMaker maker;
    dkMemBlockMakerDefaults(&maker, device,
                            AlignUp(code_size + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT));
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    reinterpret.code = dkMemBlockCreate(&maker);
    if (reinterpret.code == nullptr) {
        return false;
    }
    auto* const code = static_cast<u8*>(dkMemBlockGetCpuAddr(reinterpret.code));
    std::memcpy(code, vertex->data(), vertex->size());
    std::memcpy(code + d24s8_offset, d24s8->data(), d24s8->size());
    std::memcpy(code + color16_offset, color16->data(), color16->size());
    std::memcpy(code + alias_offset, alias->data(), alias->size());
    DkShaderMaker shader_maker;
    dkShaderMakerDefaults(&shader_maker, reinterpret.code, 0);
    dkShaderInitialize(&reinterpret.vertex, &shader_maker);
    dkShaderMakerDefaults(&shader_maker, reinterpret.code, d24s8_offset);
    dkShaderInitialize(&reinterpret.d24s8_to_rgba8, &shader_maker);
    dkShaderMakerDefaults(&shader_maker, reinterpret.code, color16_offset);
    dkShaderInitialize(&reinterpret.color16, &shader_maker);
    dkShaderMakerDefaults(&shader_maker, reinterpret.code, alias_offset);
    dkShaderInitialize(&reinterpret.alias, &shader_maker);

    dkMemBlockMakerDefaults(&maker, device, ReinterpretDataSize);
    maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    reinterpret.data = dkMemBlockCreate(&maker);
    if (reinterpret.data == nullptr) {
        return false;
    }
    reinterpret.data_cpu = static_cast<u8*>(dkMemBlockGetCpuAddr(reinterpret.data));
    reinterpret.data_gpu = dkMemBlockGetGpuAddr(reinterpret.data);

    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = DkFilter_Nearest;
    sampler.magFilter = DkFilter_Nearest;
    auto* const sampler_descriptor = reinterpret_cast<DkSamplerDescriptor*>(reinterpret.data_cpu);
    dkSamplerDescriptorInitialize(sampler_descriptor, &sampler);

    reinterpret.ring.Init(*scheduler, ReinterpretDataSize - ReinterpretRingBase);
    reinterpret.ready = true;
    return true;
}

bool TextureRuntime::ConvertD24S8ToRGBA8(Surface& source, Surface& dest,
                                         const VideoCore::TextureCopy& copy) {
    const DkImageView depth_view = source.View(true, copy.src_level);
    DkImageView stencil_view = depth_view;
    stencil_view.dsSource = DkDsSource_Stencil;
    const std::array views = {depth_view, stencil_view};
    return DrawReinterpret(source, dest, copy, reinterpret.d24s8_to_rgba8, views, {});
}

bool TextureRuntime::ConvertColor16(Surface& source, Surface& dest,
                                    const VideoCore::TextureCopy& copy) {
    const std::array views = {source.View(true, copy.src_level)};
    const std::array formats = {static_cast<s32>(source.pixel_format),
                                static_cast<s32>(dest.pixel_format)};
    return DrawReinterpret(source, dest, copy, reinterpret.color16, views, formats);
}

bool TextureRuntime::CopyAliased(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy,
                                 u32 window_begin, u32 window_end) {
    const std::array views = {source.View(true, 0)};
    const std::array params = {
        static_cast<s32>(source.pixel_format),
        static_cast<s32>(dest.pixel_format),
        static_cast<s32>(dest.addr - source.addr),
        static_cast<s32>(source.stride),
        static_cast<s32>(source.height),
        static_cast<s32>(dest.stride),
        static_cast<s32>(dest.height),
        static_cast<s32>(dest.res_scale),
        static_cast<s32>(window_begin),
        static_cast<s32>(window_end),
    };
    VideoCore::TextureCopy draw = copy;
    draw.src_offset = copy.dst_offset;
    return DrawReinterpret(source, dest, draw, reinterpret.alias, views, params);
}

bool TextureRuntime::DrawReinterpret(Surface& source, Surface& dest,
                                     const VideoCore::TextureCopy& copy, const DkShader& shader,
                                     std::span<const DkImageView> views,
                                     std::span<const s32> params) {
    if (source.Image() == nullptr || dest.Image() == nullptr) {
        return false;
    }
    if (!reinterpret.attempted && !CreateReinterpretResources()) {
        LOG_ERROR(Render, DEKO3D_NAME ": could not create the format reinterpretation shaders");
    }
    if (!reinterpret.ready) {
        return false;
    }

    const u32 slot =
        ReinterpretRingBase + reinterpret.ring.Allocate(ReinterpretSlotSize, ReinterpretSlotSize);
    const Common::Vec2i src_delta{static_cast<int>(copy.src_offset.x - copy.dst_offset.x),
                                  static_cast<int>(copy.src_offset.y - copy.dst_offset.y)};
    std::memcpy(reinterpret.data_cpu + slot, &src_delta, sizeof(src_delta));
    std::memcpy(reinterpret.data_cpu + slot + sizeof(src_delta), params.data(),
                params.size_bytes());

    auto* const descriptors = reinterpret_cast<DkImageDescriptor*>(
        reinterpret.data_cpu + slot + ReinterpretDescriptorOffset);
    for (std::size_t i = 0; i < views.size(); ++i) {
        dkImageDescriptorInitialize(&descriptors[i], &views[i], false, false);
    }

    DkCmdBuf cmdbuf = TransferBegin(GpuWork::Reinterpret);
    dkCmdBufBarrier(cmdbuf, DkBarrier_Fragments,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    const DkImageView color_view = dest.View(true, copy.dst_level);
    const DkImageView* const color_target = &color_view;
    dkCmdBufBindRenderTargets(cmdbuf, &color_target, 1, nullptr);
    const DkViewport viewport = {static_cast<float>(copy.dst_offset.x),
                                 static_cast<float>(copy.dst_offset.y),
                                 static_cast<float>(copy.extent.width),
                                 static_cast<float>(copy.extent.height),
                                 0.0f,
                                 1.0f};
    const DkScissor scissor = {copy.dst_offset.x, copy.dst_offset.y, copy.extent.width,
                               copy.extent.height};
    dkCmdBufSetViewports(cmdbuf, 0, &viewport, 1);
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

    const DkShader* const shaders[2] = {&reinterpret.vertex, &shader};
    dkCmdBufBindShaders(cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
    dkCmdBufBindImageDescriptorSet(cmdbuf,
                                   reinterpret.data_gpu + slot + ReinterpretDescriptorOffset,
                                   static_cast<u32>(views.size()));
    dkCmdBufBindSamplerDescriptorSet(cmdbuf, reinterpret.data_gpu, 1);
    dkCmdBufBindUniformBuffer(cmdbuf, DkStage_Fragment, 0, reinterpret.data_gpu + slot,
                              DK_UNIFORM_BUF_ALIGNMENT);
    std::array<DkResHandle, 2> handles{};
    for (u32 i = 0; i < views.size(); ++i) {
        handles[i] = dkMakeTextureHandle(i, 0);
    }
    dkCmdBufBindTextures(cmdbuf, DkStage_Fragment, 0, handles.data(),
                         static_cast<u32>(views.size()));
    dkCmdBufBindVtxAttribState(cmdbuf, nullptr, 0);
    dkCmdBufBindVtxBufferState(cmdbuf, nullptr, 0);
    dkCmdBufDraw(cmdbuf, DkPrimitive_Triangles, 3, 1, 0, 0);
    reinterpret.ring.Retire();

    TransferEnd();
    render_pending = true;
    return true;
}

void TextureRuntime::ClearTexture(Surface& surface, const VideoCore::TextureClear& clear) {
    if (surface.Image() == nullptr || surface.IsCompressed()) {
        return;
    }

    DkImageView view = surface.View(true, clear.texture_level);
    const auto& rect = clear.texture_rect;

    DkCmdBuf cmdbuf = TransferBegin(GpuWork::Clear);
    const DkViewport viewport = {static_cast<float>(rect.left), static_cast<float>(rect.bottom),
                                 static_cast<float>(rect.GetWidth()),
                                 static_cast<float>(rect.GetHeight()), 0.0f, 1.0f};
    const DkScissor scissor = {rect.left, rect.bottom, rect.GetWidth(), rect.GetHeight()};
    dkCmdBufSetViewports(cmdbuf, 0, &viewport, 1);
    dkCmdBufSetScissors(cmdbuf, 0, &scissor, 1);

    if (IsColorType(surface.type)) {
        const DkImageView* const color_view = &view;
        dkCmdBufBindRenderTargets(cmdbuf, &color_view, 1, nullptr);
        const auto& color = clear.value.color;
        dkCmdBufClearColorFloat(cmdbuf, 0, DkColorMask_RGBA, color.r(), color.g(), color.b(),
                                color.a());
    } else {
        dkCmdBufBindRenderTargets(cmdbuf, nullptr, 0, &view);
        dkCmdBufClearDepthStencil(cmdbuf, true, clear.value.depth, 0xFF, clear.value.stencil);
    }
    TransferEnd();
    render_pending = true;
}

bool TextureRuntime::CopyTextures(Surface& source, Surface& dest,
                                  std::span<const VideoCore::TextureCopy> copies) {
    if (source.Image() == nullptr || dest.Image() == nullptr || source.IsCompressed() ||
        dest.IsCompressed()) {
        return false;
    }

    DkCmdBuf cmdbuf = TransferBegin(GpuWork::Copy);
    for (const auto& copy : copies) {
        DkImageView src_view = source.View(true, copy.src_level);
        DkImageView dst_view = dest.View(true, copy.dst_level);
        const DkImageRect src_rect = {copy.src_offset.x, copy.src_offset.y, copy.src_layer,
                                      copy.extent.width, copy.extent.height, 1};
        const DkImageRect dst_rect = {copy.dst_offset.x, copy.dst_offset.y, copy.dst_layer,
                                      copy.extent.width, copy.extent.height, 1};
        dkCmdBufCopyImage(cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, 0);
    }
    TransferEnd();
    return true;
}

bool TextureRuntime::BlitTextures(Surface& source, Surface& dest,
                                  const VideoCore::TextureBlit& blit) {
    if (source.Image() == nullptr || dest.Image() == nullptr || source.IsCompressed() ||
        dest.IsCompressed()) {
        return false;
    }

    DkImageView src_view = source.View(true, blit.src_level);
    DkImageView dst_view = dest.View(true, blit.dst_level);
    const DkImageRect src_rect = MakeRect(blit.src_rect, blit.src_layer);
    const DkImageRect dst_rect = MakeRect(blit.dst_rect, blit.dst_layer);
    const u32 flags = BlitFlags(blit, IsColorType(source.type));

    DkCmdBuf cmdbuf = TransferBegin(GpuWork::Blit);
    dkCmdBufBlitImage(cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, flags, 0);
    TransferEnd();
    return true;
}

void TextureRuntime::GenerateMipmaps(Surface& surface) {
    if (surface.image_levels <= 1 || surface.Image() == nullptr) {
        return;
    }
    if (surface.IsCompressed()) {
        // The 2D engine can't write block formats.
        if (!surface.has_custom_mips) {
            surface.sampled_levels = 1;
            surface.UpdateSampleDescriptor();
        }
        return;
    }

    DkImage* image = surface.Image(true);
    const u32 flags =
        IsColorType(surface.type) ? DkBlitFlag_FilterLinear : DkBlitFlag_FilterNearest;
    const u32 base_width = surface.material ? surface.material->width : surface.GetScaledWidth();
    const u32 base_height =
        surface.material ? surface.material->height : surface.GetScaledHeight();

    for (u32 level = 1; level < surface.image_levels; ++level) {
        DkImageView src_view;
        dkImageViewDefaults(&src_view, image);
        src_view.mipLevelOffset = level - 1;
        src_view.mipLevelCount = 1;

        DkImageView dst_view;
        dkImageViewDefaults(&dst_view, image);
        dst_view.mipLevelOffset = level;
        dst_view.mipLevelCount = 1;

        const DkImageRect src_rect = {0, 0, 0, std::max(base_width >> (level - 1), 1u),
                                      std::max(base_height >> (level - 1), 1u), 1};
        const DkImageRect dst_rect = {0, 0, 0, std::max(base_width >> level, 1u),
                                      std::max(base_height >> level, 1u), 1};

        DkCmdBuf cmdbuf = TransferBegin(GpuWork::Blit);
        dkCmdBufBlitImage(cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, flags, 0);
        TransferEnd();
    }
}

Surface::Surface(TextureRuntime& runtime_, const VideoCore::SurfaceParams& params,
                 const VideoCore::SurfaceFlagBits& initial_flag_bits)
    : SurfaceBase{params, initial_flag_bits}, runtime{&runtime_},
      tuple{runtime_.GetFormatTuple(pixel_format)} {
    if (pixel_format == PixelFormat::Invalid || tuple.format == DkImageFormat_None) {
        return;
    }

    image_levels = levels;
    Alloc(image, allocation, width, height, levels);
    if (res_scale != 1) {
        Alloc(scaled_image, scaled_allocation, GetScaledWidth(), GetScaledHeight(), levels);
    }
    UpdateSampleDescriptor();
}

Surface::Surface(TextureRuntime& runtime_, const VideoCore::SurfaceBase& surface,
                 const VideoCore::Material* mat)
    : SurfaceBase{surface}, runtime{&runtime_}, tuple{runtime_.GetFormatTuple(mat->format)} {
    custom_format = mat->format;
    material = mat;
    if (tuple.format == DkImageFormat_None) {
        return;
    }
    image_levels = std::min<u32>(levels, std::bit_width(std::max(mat->width, mat->height)));
    Alloc(image, allocation, mat->width, mat->height, image_levels);
    if (mat->Map(VideoCore::MapType::Normal)) {
        Alloc(normal_image, normal_allocation, mat->width, mat->height, image_levels);
    }
    UpdateSampleDescriptor();
}

Surface::~Surface() = default;

void Surface::Alloc(std::unique_ptr<DkImage>& out_image, MemoryAllocation& out_alloc, u32 width_,
                    u32 height_, u32 levels_) {
    const DkImageLayout layout = MakeLayout(runtime->GetDevice(), tuple, width_, height_, levels_,
                                            texture_type == VideoCore::TextureType::CubeMap);
    const u32 size = static_cast<u32>(dkImageLayoutGetSize(&layout));
    const u32 alignment = dkImageLayoutGetAlignment(&layout);

    out_alloc = runtime->ImagePool().Allocate(size, alignment);
    if (!out_alloc) {
        LOG_ERROR(Render, DEKO3D_NAME ": failed to allocate {}x{} image ({} bytes)", width_, height_,
                  size);
        return;
    }
    out_image = std::make_unique<DkImage>();
    dkImageInitialize(out_image.get(), &layout, out_alloc.MemBlock(), out_alloc.Offset());
}

void Surface::UpdateSampleDescriptor() {
    if (Image() == nullptr) {
        return;
    }
    DkImageView view;
    dkImageViewDefaults(&view, Image());
    view.mipLevelCount = sampled_levels;
    dkImageDescriptorInitialize(&sample_descriptor, &view, false, false);
    if (normal_image) {
        dkImageViewDefaults(&view, normal_image.get());
        view.mipLevelCount = sampled_levels;
        dkImageDescriptorInitialize(&normal_descriptor, &view, false, false);
    }
}

DkImageView Surface::View(bool scaled, u32 level) const noexcept {
    DkImageView view;
    dkImageViewDefaults(&view, Image(scaled));
    view.mipLevelOffset = level;
    view.mipLevelCount = 1;
    return view;
}

void Surface::Upload(const VideoCore::BufferTextureCopy& upload,
                     const VideoCore::StagingData& staging) {
    if (!image || material) {
        return;
    }

    DkImageView view = View(false, upload.texture_level);
    const DkImageRect rect = MakeRect(upload.texture_rect);
    const DkCopyBuf src = {runtime->upload_buffer.gpu_addr + upload.buffer_offset, 0, 0};
    dkMemBlockFlushCpuCache(runtime->upload_buffer.memblock, staging.offset, staging.size);

    DkCmdBuf cmdbuf = runtime->TransferBegin(GpuWork::Upload);
    dkCmdBufCopyBufferToImage(cmdbuf, &src, &view, &rect, 0);
    runtime->TransferEnd();

    if (res_scale != 1) {
        const VideoCore::TextureBlit blit = {
            .src_level = upload.texture_level,
            .dst_level = upload.texture_level,
            .src_rect = upload.texture_rect,
            .dst_rect = upload.texture_rect * res_scale,
        };
        const bool is_color = type == SurfaceType::Color || type == SurfaceType::Texture;
        if (!is_color || !runtime->filterer->Filter(*this, blit)) {
            BlitScale(blit, true);
        }
    }
}

void Surface::UploadCustom(const VideoCore::Material* material_, u32 level) {
    const std::size_t format_index = static_cast<std::size_t>(material_->format);
    if (!image || level >= image_levels || format_index >= CUSTOM_BLOCKS.size()) {
        return;
    }
    const BlockInfo block = CUSTOM_BLOCKS[format_index];
    const u32 width = material_->width;
    const u32 height = material_->height;
    const u32 size = ((width + block.width - 1) / block.width) *
                     ((height + block.height - 1) / block.height) * block.bytes;

    const auto upload = [&](const DkImage& target, const VideoCore::CustomTexture& texture) {
        if (texture.data.size() < size) {
            LOG_ERROR(Render, DEKO3D_NAME ": custom texture {} holds {} bytes, expected {}",
                      texture.path, texture.data.size(), size);
            return;
        }
        const VideoCore::StagingData staging = runtime->FindStaging(size, true);
        std::memcpy(staging.mapped.data(), texture.data.data(), size);
        dkMemBlockFlushCpuCache(runtime->upload_buffer.memblock, staging.offset, staging.size);

        DkImageView view;
        dkImageViewDefaults(&view, &target);
        view.mipLevelOffset = level;
        view.mipLevelCount = 1;
        const DkImageRect rect = {0, 0, 0, width, height, 1};
        const DkCopyBuf src = {runtime->upload_buffer.gpu_addr + staging.offset, 0, 0};

        DkCmdBuf cmdbuf = runtime->TransferBegin(GpuWork::Upload);
        dkCmdBufCopyBufferToImage(cmdbuf, &src, &view, &rect, 0);
        runtime->TransferEnd();
    };

    upload(*image, *material_->textures[0]);
    if (const auto* normal = material_->Map(VideoCore::MapType::Normal); normal && normal_image) {
        upload(*normal_image, *normal);
    }

    if (level != 0) {
        has_custom_mips = true;
        if (sampled_levels != 0) {
            sampled_levels = 0;
            UpdateSampleDescriptor();
        }
    }
}

void Surface::Download(const VideoCore::BufferTextureCopy& download,
                       const VideoCore::StagingData& staging) {
    if (!image || material) {
        return;
    }

    if (res_scale != 1) {
        const VideoCore::TextureBlit blit = {
            .src_level = download.texture_level,
            .dst_level = download.texture_level,
            .src_rect = download.texture_rect * res_scale,
            .dst_rect = download.texture_rect,
        };
        BlitScale(blit, false);
    }

    DkImageView view = View(false, download.texture_level);
    const DkImageRect rect = MakeRect(download.texture_rect);
    const DkCopyBuf dst = {runtime->download_buffer.gpu_addr + download.buffer_offset, 0, 0};

    const DkMemBlock staging_block = runtime->download_buffer.memblock;
    dkMemBlockFlushCpuCache(staging_block, staging.offset, staging.size);

    DkCmdBuf cmdbuf = runtime->TransferBegin(GpuWork::Download);
    dkCmdBufCopyImageToBuffer(cmdbuf, &view, &rect, &dst, 0);
    constexpr u32 ThreedNop = 0x80000040;
    dkCmdBufReplayCmds(cmdbuf, &ThreedNop, 1);
    dkCmdBufBarrier(cmdbuf, DkBarrier_None, DkInvalidateFlags_L2Cache);
    runtime->download_buffer.ring.Retire();
    runtime->TransferEnd();
    static Common::HorizonProfiling::Counter downloads{"dk.downloads"};
    downloads.Add();
    runtime->FlushAndWait();
    dkMemBlockFlushCpuCache(staging_block, staging.offset, staging.size);

}

void Surface::ScaleUp(u32 new_scale, u8) {
    if (res_scale == new_scale || new_scale == 1) {
        return;
    }

    res_scale = new_scale;
    if (material) {
        return;
    }
    Alloc(scaled_image, scaled_allocation, GetScaledWidth(), GetScaledHeight(), levels);
    if (!scaled_image) {
        return;
    }
    UpdateSampleDescriptor();

    for (u32 level = 0; level < levels; ++level) {
        const VideoCore::TextureBlit blit = {
            .src_level = level,
            .dst_level = level,
            .src_rect = GetRect(level),
            .dst_rect = GetScaledRect(level),
        };
        BlitScale(blit, true);
    }
}

u32 Surface::GetInternalBytesPerPixel() const {
    switch (tuple.format) {
    case DkImageFormat_RGBA8_Unorm:
    case DkImageFormat_ZF32:
    case DkImageFormat_Z24S8:
        return 4;
    case DkImageFormat_BGR565_Unorm:
    case DkImageFormat_Z16:
        return 2;
    default:
        return GetFormatBytesPerPixel(pixel_format);
    }
}

void Surface::BlitScale(const VideoCore::TextureBlit& blit, bool up_scale) {
    if (!image || !scaled_image) {
        return;
    }

    DkImageView src_view = View(!up_scale, blit.src_level);
    DkImageView dst_view = View(up_scale, blit.dst_level);
    const DkImageRect src_rect = MakeRect(blit.src_rect, blit.src_layer);
    const DkImageRect dst_rect = MakeRect(blit.dst_rect, blit.dst_layer);
    const u32 flags = BlitFlags(blit, IsColorType(type));

    DkCmdBuf cmdbuf = runtime->TransferBegin(GpuWork::Blit);
    dkCmdBufBlitImage(cmdbuf, &src_view, &src_rect, &dst_view, &dst_rect, flags, 0);
    runtime->TransferEnd();
}

Framebuffer::Framebuffer(TextureRuntime&, const VideoCore::FramebufferParams& params,
                         const Surface* color, const Surface* depth)
    : VideoCore::FramebufferParams{params},
      res_scale{color ? color->res_scale : (depth ? depth->res_scale : 1u)} {
    if (color) {
        images[0] = color->Image(true);
        formats[0] = color->pixel_format;
    }
    if (depth) {
        images[1] = depth->Image(true);
        formats[1] = depth->pixel_format;
    }
}

Framebuffer::~Framebuffer() = default;

Sampler::Sampler(TextureRuntime&, const VideoCore::SamplerParams& params) {
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = ToDkFilter(params.min_filter);
    sampler.magFilter = ToDkFilter(params.mag_filter);
    sampler.mipFilter = ToDkMipFilter(params.mip_filter);
    sampler.maxAnisotropy = static_cast<float>(std::max(params.anisotropy, 1u));
    sampler.wrapMode[0] = ToDkWrapMode(params.wrap_s);
    sampler.wrapMode[1] = ToDkWrapMode(params.wrap_t);
    sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
    sampler.lodClampMin = static_cast<float>(params.lod_min);
    sampler.lodClampMax = static_cast<float>(params.lod_max);
    sampler.lodBias = static_cast<float>(params.lod_bias) / 256.0f;

    for (u32 i = 0; i < 4; ++i) {
        sampler.borderColor[i].value_f =
            static_cast<float>((params.border_color >> (i * 8)) & 0xFF) / 255.0f;
    }

    dkSamplerDescriptorInitialize(&descriptor, &sampler);
}

Sampler::~Sampler() = default;

} // namespace Deko3D
