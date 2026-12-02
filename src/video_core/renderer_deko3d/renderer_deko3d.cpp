// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>
#include "common/color.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/frontend/emu_window.h"
#include "core/memory.h"
#include "video_core/overlay.h"
#include "video_core/overlay_geometry.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_external.h"
#include "video_core/pica/regs_lcd.h"
#include "video_core/renderer_deko3d/dk_display_switch.h"
#include "video_core/renderer_deko3d/renderer_deko3d.h"
#include "video_core/renderer_deko3d/uam_bridge.h"
#include "video_core/renderer_vulkan/overlay_font.h"

namespace Deko3D {

namespace {
constexpr u32 CmdBufMemorySize = 256 * 1024;
// CPU-visible scratch the LCD framebuffers are decoded into before the copy.
constexpr u32 StagingMemorySize = 2 * 1024 * 1024;
constexpr u32 VertexMemorySize = 64 * 1024;
constexpr u32 StagingAlignment = 256;

// One image descriptor per screen.
constexpr u32 FontImageSlot = RendererDeko3D::NumScreens;
constexpr u32 NumImageDescriptors = RendererDeko3D::NumScreens + 1;
constexpr u32 NumSamplers = 1;
constexpr u32 SamplerSlot = 0;

constexpr u32 OverlayUniformSize = DK_UNIFORM_BUF_ALIGNMENT;
constexpr u32 OverlayMemorySize = 512 * 1024;

struct PresentVertex {
    float position[2];
    float tex_coord[2];
};

/// Decodes one row of a 3DS framebuffer into RGBA8.
void DecodeRow(Pica::PixelFormat format, const u8* src, u8* dst, u32 width) {
    const u32 bpp = Pica::BytesPerPixel(format);
    for (u32 x = 0; x < width; ++x) {
        const u8* pixel = src + x * bpp;
        Common::Vec4<u8> color;
        switch (format) {
        case Pica::PixelFormat::RGBA8:
            color = Common::Color::DecodeRGBA8(pixel);
            break;
        case Pica::PixelFormat::RGB8:
            color = Common::Color::DecodeRGB8(pixel);
            break;
        case Pica::PixelFormat::RGB565:
            color = Common::Color::DecodeRGB565(pixel);
            break;
        case Pica::PixelFormat::RGB5A1:
            color = Common::Color::DecodeRGB5A1(pixel);
            break;
        case Pica::PixelFormat::RGBA4:
            color = Common::Color::DecodeRGBA4(pixel);
            break;
        default:
            color = {0, 0, 0, 255};
            break;
        }
        dst[x * 4 + 0] = color.r();
        dst[x * 4 + 1] = color.g();
        dst[x * 4 + 2] = color.b();
        dst[x * 4 + 3] = color.a();
    }
}
} // namespace

RendererDeko3D::RendererDeko3D(Core::System& system, Pica::PicaCore& pica_,
                               Frontend::EmuWindow& window, Frontend::EmuWindow* secondary_window)
    : VideoCore::RendererBase{system, window, secondary_window}, pica{pica_} {
    // Deko3D stores the opaque nwindow here.
    void* window_handle = window.GetWindowInfo().render_surface;
    if (window_handle == nullptr) {
        LOG_ERROR(Render, "Deko3d: no native window provided.");
        return;
    }
    InitDeko3D(window_handle);
}

RendererDeko3D::~RendererDeko3D() {
    ExitDeko3D();
}

void RendererDeko3D::InitDeko3D(void* window_handle) {
    native_window = window_handle;

    DkDeviceMaker device_maker;
    dkDeviceMakerDefaults(&device_maker);
    device_maker.cbDebug = [](void*, const char* context, DkResult result, const char* message) {
        LOG_ERROR(Render, "deko3d: {} (result {}): {}", context ? context : "?",
                  static_cast<int>(result), message ? message : "");
        if (FILE* file = fopen("sdmc:/switch/dekopon/log/dk_errors.txt", "a")) {
            std::fprintf(file, "deko3d: %s (result %d): %s\n", context ? context : "?",
                         static_cast<int>(result), message ? message : "");
            std::fclose(file);
        }
    };
    device = dkDeviceCreate(&device_maker);

    // Size the swapchain to the current dock state so both 720p and 1080p are native.
    const DisplayDimensions dims = QueryDisplayDimensions();
    fb_width = dims.width;
    fb_height = dims.height;
    CreateSwapchain(native_window, fb_width, fb_height);

    // Graphics queue
    DkQueueMaker queue_maker;
    dkQueueMakerDefaults(&queue_maker, device);
    queue_maker.flags = DkQueueFlags_Graphics | DkQueueFlags_DisableZcull;
    queue_maker.perWarpScratchMemorySize = UamMaxPerWarpScratch;
    queue = dkQueueCreate(&queue_maker);

    DkMemBlockMaker memblock_maker;
    for (auto& frame : frames) {
        dkMemBlockMakerDefaults(&memblock_maker, device, CmdBufMemorySize);
        memblock_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        frame.cmdbuf_memblock = dkMemBlockCreate(&memblock_maker);

        DkCmdBufMaker cmdbuf_maker;
        dkCmdBufMakerDefaults(&cmdbuf_maker, device);
        frame.cmdbuf = dkCmdBufCreate(&cmdbuf_maker);
        dkCmdBufAddMemory(frame.cmdbuf, frame.cmdbuf_memblock, 0, CmdBufMemorySize);

        const u32 descriptor_size = AlignUp(
            NumImageDescriptors * static_cast<u32>(sizeof(DkImageDescriptor)) +
                NumSamplers * static_cast<u32>(sizeof(DkSamplerDescriptor)),
            DK_MEMBLOCK_ALIGNMENT);
        dkMemBlockMakerDefaults(&memblock_maker, device, descriptor_size);
        memblock_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        frame.descriptor_memblock = dkMemBlockCreate(&memblock_maker);
        const DkGpuAddr descriptor_base = dkMemBlockGetGpuAddr(frame.descriptor_memblock);
        frame.image_descriptor_set = descriptor_base;
        frame.sampler_descriptor_set =
            descriptor_base + NumImageDescriptors * static_cast<u32>(sizeof(DkImageDescriptor));

        dkMemBlockMakerDefaults(&memblock_maker, device, StagingMemorySize);
        memblock_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        frame.staging_memblock = dkMemBlockCreate(&memblock_maker);

        dkMemBlockMakerDefaults(&memblock_maker, device, VertexMemorySize);
        memblock_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        frame.vertex_memblock = dkMemBlockCreate(&memblock_maker);

        dkMemBlockMakerDefaults(&memblock_maker, device, OverlayMemorySize);
        memblock_maker.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        frame.overlay_memblock = dkMemBlockCreate(&memblock_maker);
    }

    shaders_ok = LoadShaders();
    if (!shaders_ok) {
        LOG_ERROR(Render, "deko3d: present shaders unavailable. Things will be broken.");
    }
    SetupSampler();
    CreateOverlayFont();

    runtime = std::make_unique<TextureRuntime>(device, queue);
    rasterizer = std::make_unique<RasterizerDeko3D>(system.Memory(), pica,
                                                    system.CustomTexManager(), *this, device, queue,
                                                    *runtime);

    render_window.UpdateCurrentFramebufferLayout(fb_width, fb_height);

    initialized = true;
    LOG_INFO(Render, "deko3d device initialized ({}x{}, {} framebuffers, shaders={})", fb_width,
             fb_height, NumFramebuffers, shaders_ok);
}

void RendererDeko3D::CreateSwapchain(void* window_handle, u32 width, u32 height) {
    DkImageLayoutMaker layout_maker;
    dkImageLayoutMakerDefaults(&layout_maker, device);
    layout_maker.flags =
        DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_HwCompression;
    layout_maker.format = DkImageFormat_RGBA8_Unorm;
    layout_maker.dimensions[0] = width;
    layout_maker.dimensions[1] = height;

    DkImageLayout framebuffer_layout;
    dkImageLayoutInitialize(&framebuffer_layout, &layout_maker);

    const u32 fb_size = AlignUp(static_cast<u32>(dkImageLayoutGetSize(&framebuffer_layout)),
                                dkImageLayoutGetAlignment(&framebuffer_layout));

    DkMemBlockMaker memblock_maker;
    dkMemBlockMakerDefaults(&memblock_maker, device, NumFramebuffers * fb_size);
    memblock_maker.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    fb_memblock = dkMemBlockCreate(&memblock_maker);

    std::array<const DkImage*, NumFramebuffers> swapchain_images{};
    for (unsigned i = 0; i < NumFramebuffers; ++i) {
        dkImageInitialize(&framebuffers[i], &framebuffer_layout, fb_memblock, i * fb_size);
        swapchain_images[i] = &framebuffers[i];
    }

    DkSwapchainMaker swapchain_maker;
    dkSwapchainMakerDefaults(&swapchain_maker, device, window_handle, swapchain_images.data(),
                             NumFramebuffers);
    swapchain = dkSwapchainCreate(&swapchain_maker);
    swap_interval = 1;
}

void RendererDeko3D::DestroySwapchain() {
    if (swapchain != nullptr) {
        dkSwapchainDestroy(swapchain);
        swapchain = nullptr;
    }
    if (fb_memblock != nullptr) {
        dkMemBlockDestroy(fb_memblock);
        fb_memblock = nullptr;
    }
}

void RendererDeko3D::UpdateDisplayMode() {
    const DisplayDimensions dims = QueryDisplayDimensions();
    if (dims.width == fb_width && dims.height == fb_height) {
        return;
    }

    dkQueueWaitIdle(queue);
    for (auto& frame : frames) {
        frame.fence_pending = false;
    }
    DestroySwapchain();
    CreateSwapchain(native_window, dims.width, dims.height);
    fb_width = dims.width;
    fb_height = dims.height;
    render_window.UpdateCurrentFramebufferLayout(fb_width, fb_height);
    LOG_INFO(Render, "deko3d: display mode changed to {}x{}", fb_width, fb_height);
}

bool RendererDeko3D::LoadShaders() {
    struct ShaderSpec {
        DkShader& shader;
        const char* path;
    };
    const std::array<ShaderSpec, 4> specs{{
        {present_vsh, "romfs:/shaders/present_vsh.dksh"},
        {present_fsh, "romfs:/shaders/present_fsh.dksh"},
        {overlay_vsh, "romfs:/shaders/overlay_vsh.dksh"},
        {overlay_fsh, "romfs:/shaders/overlay_fsh.dksh"},
    }};

    struct LoadedBlob {
        std::vector<u8> data;
        u32 offset;
    };
    std::array<LoadedBlob, specs.size()> blobs{};
    u32 total_size = 0;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        std::FILE* file = std::fopen(specs[i].path, "rb");
        if (file == nullptr) {
            LOG_ERROR(Render, "deko3d: could not open shader {}", specs[i].path);
            return false;
        }
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        std::rewind(file);
        if (size <= 0) {
            std::fclose(file);
            return false;
        }
        blobs[i].data.resize(static_cast<std::size_t>(size));
        const std::size_t read =
            std::fread(blobs[i].data.data(), 1, static_cast<std::size_t>(size), file);
        std::fclose(file);
        if (read != static_cast<std::size_t>(size)) {
            return false;
        }
        blobs[i].offset = total_size;
        total_size += AlignUp(static_cast<u32>(size), DK_SHADER_CODE_ALIGNMENT);
    }

    const u32 code_size = AlignUp(total_size, DK_MEMBLOCK_ALIGNMENT);
    DkMemBlockMaker memblock_maker;
    dkMemBlockMakerDefaults(&memblock_maker, device, code_size);
    memblock_maker.flags =
        DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    code_memblock = dkMemBlockCreate(&memblock_maker);
    if (code_memblock == nullptr) {
        return false;
    }

    u8* const code_base = static_cast<u8*>(dkMemBlockGetCpuAddr(code_memblock));
    for (std::size_t i = 0; i < specs.size(); ++i) {
        std::memcpy(code_base + blobs[i].offset, blobs[i].data.data(), blobs[i].data.size());
        DkShaderMaker shader_maker;
        dkShaderMakerDefaults(&shader_maker, code_memblock, blobs[i].offset);
        dkShaderInitialize(&specs[i].shader, &shader_maker);
    }
    return true;
}

void RendererDeko3D::SetupSampler() {
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = DkFilter_Linear;
    sampler.magFilter = DkFilter_Linear;
    sampler.wrapMode[0] = DkWrapMode_ClampToEdge;
    sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
    sampler.wrapMode[2] = DkWrapMode_ClampToEdge;

    DkSamplerDescriptor descriptor;
    dkSamplerDescriptorInitialize(&descriptor, &sampler);

    DkCmdBuf cmdbuf = frames[0].cmdbuf;
    dkCmdBufClear(cmdbuf);
    dkCmdBufAddMemory(cmdbuf, frames[0].cmdbuf_memblock, 0, CmdBufMemorySize);
    for (auto& frame : frames) {
        dkCmdBufPushData(cmdbuf,
                         frame.sampler_descriptor_set + SamplerSlot * sizeof(DkSamplerDescriptor),
                         &descriptor, sizeof(descriptor));
    }
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmdbuf));
    dkQueueWaitIdle(queue);
    dkCmdBufClear(cmdbuf);
}

void RendererDeko3D::CreateOverlayFont() {
    namespace OverlayFont = Vulkan::OverlayFont;
    constexpr u32 Width = OverlayFont::kAtlasWidth;
    constexpr u32 Height = OverlayFont::kAtlasHeight;

    DkImageLayoutMaker layout_maker;
    dkImageLayoutMakerDefaults(&layout_maker, device);
    layout_maker.format = DkImageFormat_R8_Unorm;
    layout_maker.dimensions[0] = Width;
    layout_maker.dimensions[1] = Height;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &layout_maker);

    DkMemBlockMaker memblock_maker;
    dkMemBlockMakerDefaults(&memblock_maker, device,
                            AlignUp(static_cast<u32>(dkImageLayoutGetSize(&layout)),
                                    DK_MEMBLOCK_ALIGNMENT));
    memblock_maker.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    overlay_font_memblock = dkMemBlockCreate(&memblock_maker);
    dkImageInitialize(&overlay_font_image, &layout, overlay_font_memblock, 0);

    // The per-frame staging block is idle at init and far larger than the atlas.
    static_assert(sizeof(OverlayFont::kAtlas) <= StagingMemorySize);
    FrameContext& frame = frames[0];
    std::memcpy(dkMemBlockGetCpuAddr(frame.staging_memblock), OverlayFont::kAtlas,
                sizeof(OverlayFont::kAtlas));

    DkImageView view;
    dkImageViewDefaults(&view, &overlay_font_image);
    dkImageDescriptorInitialize(&overlay_font_descriptor, &view, false, false);

    DkCmdBuf cmdbuf = frame.cmdbuf;
    dkCmdBufClear(cmdbuf);
    dkCmdBufAddMemory(cmdbuf, frame.cmdbuf_memblock, 0, CmdBufMemorySize);
    const DkImageRect rect = {0, 0, 0, Width, Height, 1};
    const DkCopyBuf src = {dkMemBlockGetGpuAddr(frame.staging_memblock), 0, 0};
    dkCmdBufCopyBufferToImage(cmdbuf, &src, &view, &rect, 0);
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(cmdbuf));
    dkQueueWaitIdle(queue);
    dkCmdBufClear(cmdbuf);
    overlay_font_ok = true;
}

void RendererDeko3D::ConfigureScreenTexture(ScreenTexture& screen, u32 width, u32 height,
                                            u32 format, bool reversed) {
    if (screen.valid && screen.width == width && screen.height == height &&
        screen.format == format && screen.reversed == reversed) {
        return;
    }
    if (screen.memblock != nullptr) {
        dkMemBlockDestroy(screen.memblock);
        screen.memblock = nullptr;
    }

    DkImageLayoutMaker layout_maker;
    dkImageLayoutMakerDefaults(&layout_maker, device);
    layout_maker.format = static_cast<DkImageFormat>(format);
    layout_maker.dimensions[0] = width;
    layout_maker.dimensions[1] = height;

    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &layout_maker);

    const u32 image_size = AlignUp(static_cast<u32>(dkImageLayoutGetSize(&layout)),
                                   dkImageLayoutGetAlignment(&layout));
    const u32 block_size = AlignUp(image_size, DK_MEMBLOCK_ALIGNMENT);

    DkMemBlockMaker memblock_maker;
    dkMemBlockMakerDefaults(&memblock_maker, device, block_size);
    memblock_maker.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    screen.memblock = dkMemBlockCreate(&memblock_maker);

    dkImageInitialize(&screen.image, &layout, screen.memblock, 0);

    DkImageView view;
    dkImageViewDefaults(&view, &screen.image);
    if (reversed) {
        view.swizzle[0] = DkImageSwizzle_Alpha;
        view.swizzle[1] = DkImageSwizzle_Blue;
        view.swizzle[2] = DkImageSwizzle_Green;
        view.swizzle[3] = DkImageSwizzle_Red;
    }
    dkImageDescriptorInitialize(&screen.descriptor, &view, false, false);

    screen.width = width;
    screen.height = height;
    screen.format = format;
    screen.reversed = reversed;
    screen.valid = true;
}

void RendererDeko3D::UploadScreen(FrameContext& frame, ScreenTexture& screen,
                                  const Pica::FramebufferConfig& framebuffer, PAddr framebuffer_addr,
                                  const Pica::ColorFill& color_fill) {
    u32 width = framebuffer.width;
    u32 height = framebuffer.height;

    if (color_fill.is_enabled) {
        width = 1;
        height = 1;
    }
    if (width == 0 || height == 0) {
        screen.valid = false;
        return;
    }

    RasterizerDeko3D::DisplaySource source;
    if (!color_fill.is_enabled && rasterizer &&
        rasterizer->AccelerateDisplay(framebuffer, framebuffer_addr, source)) {
        screen.present_descriptor = source.descriptor;
        screen.u_top = source.u_top;
        screen.u_bottom = source.u_bottom;
        screen.v_left = source.v_left;
        screen.v_right = source.v_right;
        screen.valid = true;
        return;
    }

    // Formats the GPU can sample natively skip the per-pixel decode.
    bool direct = false;
    u32 dk_format = DkImageFormat_RGBA8_Unorm;
    u32 bpp = 4;
    if (!color_fill.is_enabled) {
        switch (framebuffer.color_format) {
        case Pica::PixelFormat::RGBA8:
            direct = true;
            break;
        case Pica::PixelFormat::RGB565:
            direct = true;
            dk_format = DkImageFormat_BGR565_Unorm;
            bpp = 2;
            break;
        default:
            break;
        }
    }
    const bool reversed = direct && dk_format == DkImageFormat_RGBA8_Unorm;

    ConfigureScreenTexture(screen, width, height, dk_format, reversed);
    screen.present_descriptor = screen.descriptor;
    screen.u_top = 1.0f;
    screen.u_bottom = 0.0f;
    screen.v_left = 0.0f;
    screen.v_right = 1.0f;

    const u32 dst_pitch = width * bpp;
    const u32 upload_size = dst_pitch * height;
    frame.staging_offset = AlignUp(frame.staging_offset, StagingAlignment);
    if (frame.staging_offset + upload_size > StagingMemorySize) {
        frame.staging_offset = 0;
    }
    u8* const staging =
        static_cast<u8*>(dkMemBlockGetCpuAddr(frame.staging_memblock)) + frame.staging_offset;
    const DkGpuAddr staging_addr =
        dkMemBlockGetGpuAddr(frame.staging_memblock) + frame.staging_offset;
    frame.staging_offset += upload_size;

    if (color_fill.is_enabled) {
        const Common::Vec3<u8> fill = color_fill.AsVector();
        staging[0] = fill.r();
        staging[1] = fill.g();
        staging[2] = fill.b();
        staging[3] = 255;
    } else {
        // Lets the rasterizer flush GPU-rendered output first.
        rasterizer->FlushRegion(framebuffer_addr, framebuffer.stride * height);
        const u8* fb_data = system.Memory().GetPhysicalPointer(framebuffer_addr);
        if (fb_data == nullptr) {
            screen.valid = false;
            return;
        }
        if (direct) {
            const u32 row_bytes = width * bpp;
            for (u32 y = 0; y < height; ++y) {
                std::memcpy(staging + y * dst_pitch, fb_data + y * framebuffer.stride, row_bytes);
            }
        } else {
            for (u32 y = 0; y < height; ++y) {
                DecodeRow(framebuffer.color_format, fb_data + y * framebuffer.stride,
                          staging + y * dst_pitch, width);
            }
        }
    }

    DkImageView view;
    dkImageViewDefaults(&view, &screen.image);
    const DkImageRect rect = {0, 0, 0, width, height, 1};
    const DkCopyBuf copy_src = {staging_addr, 0, 0};
    dkCmdBufCopyBufferToImage(frame.cmdbuf, &copy_src, &view, &rect, 0);
}

void RendererDeko3D::PrepareScreens(FrameContext& frame) {
    const auto& framebuffer_config = pica.regs.framebuffer_config;
    const auto& regs_lcd = pica.regs_lcd;

    const auto& top = framebuffer_config[0];
    const auto& bottom = framebuffer_config[1];

    const PAddr top_addr = top.active_fb == 0 ? top.address_left1 : top.address_left2;
    const PAddr bottom_addr = bottom.active_fb == 0 ? bottom.address_left1 : bottom.address_left2;

    UploadScreen(frame, frame.screens[0], top, top_addr, regs_lcd.color_fill_top);
    UploadScreen(frame, frame.screens[1], bottom, bottom_addr, regs_lcd.color_fill_bottom);
}

void RendererDeko3D::DrawScreenQuad(FrameContext& frame, u32 image_slot,
                                    const ScreenTexture& screen,
                                    const Common::Rectangle<u32>& rect) {
    const auto ndc_x = [this](float px) { return px / static_cast<float>(fb_width) * 2.0f - 1.0f; };
    const auto ndc_y = [this](float py) { return py / static_cast<float>(fb_height) * 2.0f - 1.0f; };

    const float x0 = ndc_x(static_cast<float>(rect.left));
    const float x1 = ndc_x(static_cast<float>(rect.right));
    const float y0 = ndc_y(static_cast<float>(rect.top));
    const float y1 = ndc_y(static_cast<float>(rect.bottom));

    // Texcoords are transposed (U<->window-Y, V<->window-X).
    const PresentVertex vertices[4] = {
        {{x0, y0}, {screen.u_top, screen.v_left}},
        {{x1, y0}, {screen.u_top, screen.v_right}},
        {{x0, y1}, {screen.u_bottom, screen.v_left}},
        {{x1, y1}, {screen.u_bottom, screen.v_right}},
    };

    frame.vertex_offset = AlignUp(frame.vertex_offset, static_cast<u32>(sizeof(PresentVertex)));
    if (frame.vertex_offset + sizeof(vertices) > VertexMemorySize) {
        frame.vertex_offset = 0;
    }
    std::memcpy(static_cast<u8*>(dkMemBlockGetCpuAddr(frame.vertex_memblock)) + frame.vertex_offset,
                vertices, sizeof(vertices));
    const DkGpuAddr vertex_addr =
        dkMemBlockGetGpuAddr(frame.vertex_memblock) + frame.vertex_offset;
    frame.vertex_offset += sizeof(vertices);

    const DkResHandle texture_handle = dkMakeTextureHandle(image_slot, SamplerSlot);
    dkCmdBufBindTextures(frame.cmdbuf, DkStage_Fragment, 0, &texture_handle, 1);
    dkCmdBufBindVtxBuffer(frame.cmdbuf, 0, vertex_addr, sizeof(vertices));
    dkCmdBufDraw(frame.cmdbuf, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
}

void RendererDeko3D::DrawOverlay(FrameContext& frame, const VideoCore::OverlayGeometry& geometry) {
    if (geometry.Empty()) {
        return;
    }
    const u32 bytes = static_cast<u32>(geometry.vertices.size() * sizeof(float));
    const u32 offset = AlignUp(frame.overlay_offset, static_cast<u32>(sizeof(PresentVertex)));
    if (offset + bytes > OverlayMemorySize) {
        LOG_WARNING(Render, "deko3d: overlay needs {} bytes, out of space", bytes);
        return;
    }
    frame.overlay_offset = offset + bytes;

    std::memcpy(static_cast<u8*>(dkMemBlockGetCpuAddr(frame.overlay_memblock)) + offset,
                geometry.vertices.data(), bytes);

    const DkGpuAddr base = dkMemBlockGetGpuAddr(frame.overlay_memblock);
    dkCmdBufBindVtxBuffer(frame.cmdbuf, 0, base + offset, bytes);
    for (const auto& batch : geometry.batches) {
        dkCmdBufPushConstants(frame.cmdbuf, base, OverlayUniformSize, 0, sizeof(batch.color),
                              batch.color.data());
        dkCmdBufDraw(frame.cmdbuf, DkPrimitive_Triangles, batch.count, 1, batch.first, 0);
    }
}

void RendererDeko3D::DrawOverlays(FrameContext& frame) {
    const auto& layout = render_window.GetFramebufferLayout();
    const auto now = std::chrono::steady_clock::now();

    std::array<VideoCore::OverlayGeometry, 4> overlays;
    if (Settings::values.show_fps.GetValue()) {
        if (overlay_last_update.time_since_epoch().count() == 0 ||
            now - overlay_last_update >= std::chrono::milliseconds(500)) {
            overlay_game_fps = static_cast<float>(system.GetLastPerfStats().game_fps);
            overlay_last_update = now;
        }
        overlays[0] = VideoCore::BuildFpsOverlay(layout, overlay_game_fps);
    }
    if (Settings::values.show_shader_compile_notice.GetValue()) {
        const u32 pending = VideoCore::GetPendingShaderCompiles();
        if (pending > 0) {
            shader_notice_until = now + std::chrono::milliseconds(500);
        }
        if (now < shader_notice_until) {
            overlays[1] = VideoCore::BuildShaderNoticeOverlay(layout, pending);
        }
    }
    overlays[2] = VideoCore::BuildToastOverlay(layout, VideoCore::GetOverlayToast());
    if (VideoCore::IsOverlayMenuVisible()) {
        overlays[3] = VideoCore::BuildQuickMenuOverlay(layout, VideoCore::GetOverlayMenuState());
    }
    if (std::all_of(overlays.begin(), overlays.end(), [](const auto& o) { return o.Empty(); })) {
        return;
    }

    DkColorState color_state;
    dkColorStateDefaults(&color_state);
    dkColorStateSetBlendEnable(&color_state, 0, true);
    DkBlendState blend_state;
    dkBlendStateDefaults(&blend_state);
    dkBlendStateSetFactors(&blend_state, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha,
                           DkBlendFactor_One, DkBlendFactor_InvSrcAlpha);
    dkCmdBufBindColorState(frame.cmdbuf, &color_state);
    dkCmdBufBindBlendStates(frame.cmdbuf, 0, &blend_state, 1);

    const DkShader* shaders[2] = {&overlay_vsh, &overlay_fsh};
    dkCmdBufBindShaders(frame.cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
    const DkResHandle font_handle = dkMakeTextureHandle(FontImageSlot, SamplerSlot);
    dkCmdBufBindTextures(frame.cmdbuf, DkStage_Fragment, 0, &font_handle, 1);
    dkCmdBufBindUniformBuffer(frame.cmdbuf, DkStage_Fragment, 0,
                              dkMemBlockGetGpuAddr(frame.overlay_memblock), OverlayUniformSize);
    frame.overlay_offset = OverlayUniformSize;

    for (const auto& overlay : overlays) {
        DrawOverlay(frame, overlay);
    }
}

void RendererDeko3D::Present(FrameContext& frame) {
    const int slot = dkQueueAcquireImage(queue, swapchain);

    DkImageView target_view;
    dkImageViewDefaults(&target_view, &framebuffers[slot]);
    dkCmdBufBindRenderTarget(frame.cmdbuf, &target_view, nullptr);

    const DkViewport viewport = {
        0.0f, 0.0f, static_cast<float>(fb_width), static_cast<float>(fb_height), 0.0f, 1.0f};
    const DkScissor scissor = {0, 0, fb_width, fb_height};
    dkCmdBufSetViewports(frame.cmdbuf, 0, &viewport, 1);
    SetClipSpaceYDown(frame.cmdbuf);
    dkCmdBufSetScissors(frame.cmdbuf, 0, &scissor, 1);
    dkCmdBufClearColorFloat(frame.cmdbuf, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);

    if (shaders_ok) {
        // Make sure the uploads and descriptor writes are visible to the sampler before drawing.
        for (u32 i = 0; i < NumScreens; ++i) {
            if (frame.screens[i].valid) {
                dkCmdBufPushData(frame.cmdbuf,
                                 frame.image_descriptor_set + i * sizeof(DkImageDescriptor),
                                 &frame.screens[i].present_descriptor,
                                 sizeof(DkImageDescriptor));
            }
        }
        if (overlay_font_ok) {
            dkCmdBufPushData(frame.cmdbuf,
                             frame.image_descriptor_set + FontImageSlot * sizeof(DkImageDescriptor),
                             &overlay_font_descriptor, sizeof(DkImageDescriptor));
        }
        dkCmdBufBarrier(frame.cmdbuf, DkBarrier_Full,
                        DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

        DkRasterizerState rasterizer_state;
        DkColorState color_state;
        DkColorWriteState color_write_state;
        dkRasterizerStateDefaults(&rasterizer_state);
        dkColorStateDefaults(&color_state);
        dkColorWriteStateDefaults(&color_write_state);
        rasterizer_state.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(frame.cmdbuf, &rasterizer_state);
        dkCmdBufBindColorState(frame.cmdbuf, &color_state);
        dkCmdBufBindColorWriteState(frame.cmdbuf, &color_write_state);

        DkDepthStencilState depth_state;
        dkDepthStencilStateDefaults(&depth_state);
        depth_state.depthTestEnable = false;
        depth_state.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(frame.cmdbuf, &depth_state);

        const DkShader* shaders[2] = {&present_vsh, &present_fsh};
        dkCmdBufBindShaders(frame.cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
        dkCmdBufBindImageDescriptorSet(frame.cmdbuf, frame.image_descriptor_set,
                                       NumImageDescriptors);
        dkCmdBufBindSamplerDescriptorSet(frame.cmdbuf, frame.sampler_descriptor_set, NumSamplers);

        static const DkVtxAttribState attribs[2] = {
            {0, 0, offsetof(PresentVertex, position), DkVtxAttribSize_2x32, DkVtxAttribType_Float,
             0},
            {0, 0, offsetof(PresentVertex, tex_coord), DkVtxAttribSize_2x32, DkVtxAttribType_Float,
             0},
        };
        static const DkVtxBufferState buffer_state = {sizeof(PresentVertex), 0};
        dkCmdBufBindVtxAttribState(frame.cmdbuf, attribs, 2);
        dkCmdBufBindVtxBufferState(frame.cmdbuf, &buffer_state, 1);

        const auto& layout = render_window.GetFramebufferLayout();
        if (frame.screens[0].valid && layout.top_screen_enabled) {
            DrawScreenQuad(frame, 0, frame.screens[0], layout.top_screen);
        }
        if (frame.screens[1].valid && layout.bottom_screen_enabled) {
            DrawScreenQuad(frame, 1, frame.screens[1], layout.bottom_screen);
        }
        if (overlay_font_ok) {
            DrawOverlays(frame);
        }
    }

    if (runtime) {
        runtime->GetScheduler().Flush();
    }
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(frame.cmdbuf));
    // Signal so the next reuse of this context waits precisely on this frame's GPU work.
    dkQueueSignalFence(queue, &frame.fence, false);
    frame.fence_pending = true;
    const u32 wanted_interval = Settings::values.use_vsync.GetValue() ? 1 : 0;
    if (wanted_interval != swap_interval) {
        swap_interval = wanted_interval;
        dkSwapchainSetSwapInterval(swapchain, swap_interval);
    }
    dkQueuePresentImage(queue, swapchain, slot);
}

void RendererDeko3D::SwapBuffers() {
    if (!initialized) {
        EndFrame();
        return;
    }

    UpdateDisplayMode();

    if (rasterizer) {
        rasterizer->TickFrame();
    }

    frame_index = (frame_index + 1) % NumFramesInFlight;
    FrameContext& frame = frames[frame_index];
    if (frame.fence_pending) {
        dkFenceWait(&frame.fence, -1);
        frame.fence_pending = false;
    }

    // Open a fresh command list for this frame.
    dkCmdBufClear(frame.cmdbuf);
    dkCmdBufAddMemory(frame.cmdbuf, frame.cmdbuf_memblock, 0, CmdBufMemorySize);
    frame.staging_offset = 0;
    frame.vertex_offset = 0;
    frame.overlay_offset = 0;

    PrepareScreens(frame);
    Present(frame);
    EndFrame();
}

void RendererDeko3D::TryPresent(int, bool) {
}

void RendererDeko3D::ExitDeko3D() {
    if (queue != nullptr) {
        dkQueueWaitIdle(queue);
    }
    rasterizer.reset();
    runtime.reset();
    for (auto& frame : frames) {
        for (auto& screen : frame.screens) {
            if (screen.memblock != nullptr) {
                dkMemBlockDestroy(screen.memblock);
                screen.memblock = nullptr;
            }
        }
        if (frame.cmdbuf != nullptr) {
            dkCmdBufDestroy(frame.cmdbuf);
            frame.cmdbuf = nullptr;
        }
        if (frame.vertex_memblock != nullptr) {
            dkMemBlockDestroy(frame.vertex_memblock);
            frame.vertex_memblock = nullptr;
        }
        if (frame.overlay_memblock != nullptr) {
            dkMemBlockDestroy(frame.overlay_memblock);
            frame.overlay_memblock = nullptr;
        }
        if (frame.staging_memblock != nullptr) {
            dkMemBlockDestroy(frame.staging_memblock);
            frame.staging_memblock = nullptr;
        }
        if (frame.descriptor_memblock != nullptr) {
            dkMemBlockDestroy(frame.descriptor_memblock);
            frame.descriptor_memblock = nullptr;
        }
        if (frame.cmdbuf_memblock != nullptr) {
            dkMemBlockDestroy(frame.cmdbuf_memblock);
            frame.cmdbuf_memblock = nullptr;
        }
    }
    if (queue != nullptr) {
        dkQueueDestroy(queue);
        queue = nullptr;
    }
    if (code_memblock != nullptr) {
        dkMemBlockDestroy(code_memblock);
        code_memblock = nullptr;
    }
    if (overlay_font_memblock != nullptr) {
        dkMemBlockDestroy(overlay_font_memblock);
        overlay_font_memblock = nullptr;
    }
    DestroySwapchain();
    if (device != nullptr) {
        dkDeviceDestroy(device);
        device = nullptr;
    }
    initialized = false;
}

} // namespace Deko3D
