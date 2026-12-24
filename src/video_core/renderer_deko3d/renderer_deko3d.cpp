// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <vector>
#include <atomic>
#include "common/deko3d_name.h"
#include "common/color.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "core/3ds.h"
#include "core/core.h"
#include "core/frontend/emu_window.h"
#include "core/memory.h"
#include "core/perf_stats.h"
#include "video_core/frame_generation.h"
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

constexpr u32 FontImageSlot = RendererDeko3D::NumScreens;
constexpr u32 FgRealImageSlot = FontImageSlot + 1;
constexpr u32 FgGeneratedImageSlot = FgRealImageSlot + 1;
constexpr u32 MaxGeneratedFrames = 3;
constexpr u32 NumImageDescriptors = FgGeneratedImageSlot + MaxGeneratedFrames;
#ifdef ENABLE_LSFG
static_assert(MaxGeneratedFrames == FrameGenerator::MaxGeneratedFrames);
#endif
constexpr u32 NumSamplers = 2;
constexpr u32 LinearSampler = 0;
constexpr u32 NearestSampler = 1;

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
void ClearToBackground(DkCmdBuf cmdbuf) {
    dkCmdBufClearColorFloat(cmdbuf, 0, DkColorMask_RGBA, Settings::values.bg_red.GetValue(),
                            Settings::values.bg_green.GetValue(),
                            Settings::values.bg_blue.GetValue(), 1.0f);
}

bool WantsHighRefresh() {
#if defined(__SWITCH2__) && defined(ENABLE_LSFG)
    return Settings::values.use_frame_generation.GetValue();
#else
    return false;
#endif
}

} // namespace

RendererDeko3D::RendererDeko3D(Core::System& system, Pica::PicaCore& pica_,
                               Frontend::EmuWindow& window, Frontend::EmuWindow* secondary_window)
    : VideoCore::RendererBase{system, window, secondary_window}, pica{pica_} {
    // deko3d stores the opaque nwindow here.
    void* window_handle = window.GetWindowInfo().render_surface;
    if (window_handle == nullptr) {
        LOG_ERROR(Render, DEKO3D_NAME ": no native window provided.");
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
        static std::atomic<int> warnings{0};
        if (result == DkResult_Success && warnings.fetch_add(1) >= 8) {
            return;
        }
        LOG_ERROR(Render, DEKO3D_NAME ": {} (result {}): {}", context ? context : "?",
                  static_cast<int>(result), message ? message : "");
        if (FILE* file = fopen("sdmc:/switch/dekopon/log/dk_errors.txt", "a")) {
            std::fprintf(file, DEKO3D_NAME ": %s (result %d): %s\n", context ? context : "?",
                         static_cast<int>(result), message ? message : "");
            std::fclose(file);
        }
    };
    device = dkDeviceCreate(&device_maker);

    // Size the swapchain to the current dock state so the output is native.
    const DisplayDimensions dims = QueryDisplayDimensions(WantsHighRefresh());
    fb_width = dims.width;
    fb_height = dims.height;
    CreateSwapchain(native_window, fb_width, fb_height);

    // Graphics queue
    DkQueueMaker queue_maker;
    dkQueueMakerDefaults(&queue_maker, device);
    queue_maker.flags = DkQueueFlags_Graphics | DkQueueFlags_DisableZcull;
#ifdef ENABLE_LSFG
    queue_maker.flags |= DkQueueFlags_Compute;
#endif
    queue_maker.perWarpScratchMemorySize = UamMaxPerWarpScratch;
#ifdef __SWITCH2__
    queue_maker.commandMemorySize = 8 * 1024 * 1024;
    queue_maker.flushThreshold = queue_maker.commandMemorySize;
#endif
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
        LOG_ERROR(Render, DEKO3D_NAME ": present shaders unavailable. Things will be broken.");
    }
    SetupSamplers();
    CreateOverlayFont();

    runtime = std::make_unique<TextureRuntime>(device, queue);
    rasterizer = std::make_unique<RasterizerDeko3D>(system.Memory(), pica,
                                                    system.CustomTexManager(), *this, device, queue,
                                                    *runtime);

    render_window.UpdateCurrentFramebufferLayout(fb_width, fb_height);
    render_window.OnOutputResized(fb_width, fb_height);

    initialized = true;
    LOG_INFO(Render, DEKO3D_NAME " device initialized ({}x{}, {} framebuffers, shaders={})", fb_width,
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

void RendererDeko3D::UpdateCurrentFramebufferLayout(bool is_portrait_mode) {
    render_window.UpdateCurrentFramebufferLayout(fb_width, fb_height, is_portrait_mode);
}

bool RendererDeko3D::UpdateDisplayMode() {
    const DisplayDimensions dims = QueryDisplayDimensions(WantsHighRefresh());
    if (dims.width == fb_width && dims.height == fb_height) {
        return false;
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
    render_window.OnOutputResized(fb_width, fb_height);
    high_refresh_wanted = !WantsHighRefresh();
    LOG_INFO(Render, DEKO3D_NAME ": display mode changed to {}x{}", fb_width, fb_height);
    return true;
}

bool RendererDeko3D::LoadShaders() {
    struct ShaderSpec {
        DkShader& shader;
        const char* path;
    };
    const std::array<ShaderSpec, 6> specs{{
        {present_vsh, "romfs:/shaders/present_vsh.dksh"},
        {present_fsh, "romfs:/shaders/present_fsh.dksh"},
        {anaglyph_fsh, "romfs:/shaders/present_anaglyph_fsh.dksh"},
        {interlaced_fsh, "romfs:/shaders/present_interlaced_fsh.dksh"},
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
            LOG_ERROR(Render, DEKO3D_NAME ": could not open shader {}", specs[i].path);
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

    const u32 code_size =
        AlignUp(total_size + DK_SHADER_CODE_UNUSABLE_SIZE, DK_MEMBLOCK_ALIGNMENT);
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

void RendererDeko3D::SetupSamplers() {
    std::array<DkSamplerDescriptor, NumSamplers> descriptors;
    for (u32 slot = 0; slot < NumSamplers; ++slot) {
        DkSampler sampler;
        dkSamplerDefaults(&sampler);
        sampler.minFilter = slot == LinearSampler ? DkFilter_Linear : DkFilter_Nearest;
        sampler.magFilter = sampler.minFilter;
        sampler.wrapMode[0] = DkWrapMode_ClampToEdge;
        sampler.wrapMode[1] = DkWrapMode_ClampToEdge;
        sampler.wrapMode[2] = DkWrapMode_ClampToEdge;
        dkSamplerDescriptorInitialize(&descriptors[slot], &sampler);
    }

    DkCmdBuf cmdbuf = frames[0].cmdbuf;
    dkCmdBufClear(cmdbuf);
    dkCmdBufAddMemory(cmdbuf, frames[0].cmdbuf_memblock, 0, CmdBufMemorySize);
    for (auto& frame : frames) {
        dkCmdBufPushData(cmdbuf, frame.sampler_descriptor_set, descriptors.data(),
                         sizeof(descriptors));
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
    const auto& layout = render_window.GetFramebufferLayout();

    std::array<bool, NumScreens> presented{};
    if (layout.top_screen_enabled) {
        if (layout.render_3d_mode == Settings::StereoRenderOption::Off) {
            presented[static_cast<u32>(Settings::values.mono_render_option.GetValue())] = true;
        } else {
            presented[0] = presented[1] = true;
        }
    }
    presented[2] = layout.bottom_screen_enabled;

    for (u32 i = 0; i < NumScreens; ++i) {
        if (!presented[i]) {
            frame.screens[i].valid = false;
            continue;
        }
        const u32 fb_id = i == 2 ? 1 : 0;
        const auto& framebuffer = framebuffer_config[fb_id];
        const bool right_eye =
            i == 1 && framebuffer.address_right1 != 0 && framebuffer.address_right2 != 0;
        const PAddr address =
            framebuffer.active_fb == 0
                ? (right_eye ? framebuffer.address_right1 : framebuffer.address_left1)
                : (right_eye ? framebuffer.address_right2 : framebuffer.address_left2);
        UploadScreen(frame, frame.screens[i], framebuffer, address,
                     fb_id == 0 ? regs_lcd.color_fill_top : regs_lcd.color_fill_bottom);
    }
}

void RendererDeko3D::DrawScreenQuad(FrameContext& frame, const Layout::FramebufferLayout& layout,
                                    u32 left, u32 right, float x, float y, float w, float h) {
    if (!frame.screens[left].valid) {
        return;
    }
    if (!frame.screens[right].valid) {
        right = left;
    }
    const ScreenTexture& screen = frame.screens[left];

    const float x0 = x / static_cast<float>(layout.width) * 2.0f - 1.0f;
    const float x1 = (x + w) / static_cast<float>(layout.width) * 2.0f - 1.0f;
    const float y0 = y / static_cast<float>(layout.height) * 2.0f - 1.0f;
    const float y1 = (y + h) / static_cast<float>(layout.height) * 2.0f - 1.0f;

    // Texcoords are transposed (U<->window-Y, V<->window-X).
    const float ut = screen.u_top;
    const float ub = screen.u_bottom;
    const float vl = screen.v_left;
    const float vr = screen.v_right;
    // Top left, top right, bottom left, bottom right.
    std::array<std::array<float, 2>, 4> uv;
    switch (layout.GetOrientation()) {
    case Layout::DisplayOrientation::Portrait:
        uv = {{{ut, vr}, {ub, vr}, {ut, vl}, {ub, vl}}};
        break;
    case Layout::DisplayOrientation::LandscapeFlipped:
        uv = {{{ub, vr}, {ub, vl}, {ut, vr}, {ut, vl}}};
        break;
    case Layout::DisplayOrientation::PortraitFlipped:
        uv = {{{ub, vl}, {ut, vl}, {ub, vr}, {ut, vr}}};
        break;
    case Layout::DisplayOrientation::Landscape:
    default:
        uv = {{{ut, vl}, {ut, vr}, {ub, vl}, {ub, vr}}};
        break;
    }

    const u32 sampler = Settings::values.filter_mode.GetValue() ? LinearSampler : NearestSampler;
    DrawQuad(frame, left, right, sampler,
             {
                 x0, y0, uv[0][0], uv[0][1], //
                 x1, y0, uv[1][0], uv[1][1], //
                 x0, y1, uv[2][0], uv[2][1], //
                 x1, y1, uv[3][0], uv[3][1], //
             });
}

void RendererDeko3D::DrawScreen(FrameContext& frame, const Layout::FramebufferLayout& layout,
                                bool bottom, const Common::Rectangle<u32>& rect) {
    if (bottom ? !layout.bottom_screen_enabled : !layout.top_screen_enabled) {
        return;
    }
    const float x = static_cast<float>(rect.left);
    const float y = static_cast<float>(rect.top);
    const float w = static_cast<float>(rect.GetWidth());
    const float h = static_cast<float>(rect.GetHeight());
    const float half = static_cast<float>(layout.width / 2);

    const bool swap_eyes = Settings::values.swap_eyes_3d.GetValue();
    const u32 left = bottom ? 2 : (swap_eyes ? 1 : 0);
    const u32 right = bottom ? 2 : (swap_eyes ? 0 : 1);

    switch (layout.render_3d_mode) {
    case Settings::StereoRenderOption::Off: {
        const u32 eye =
            bottom ? 2 : static_cast<u32>(Settings::values.mono_render_option.GetValue());
        DrawScreenQuad(frame, layout, eye, eye, x, y, w, h);
        break;
    }
    case Settings::StereoRenderOption::SideBySide:
        DrawScreenQuad(frame, layout, left, left, x / 2, y, w / 2, h);
        DrawScreenQuad(frame, layout, right, right, x / 2 + half, y, w / 2, h);
        break;
    case Settings::StereoRenderOption::SideBySideFull:
        DrawScreenQuad(frame, layout, left, left, x, y, w, h);
        DrawScreenQuad(frame, layout, right, right, x + half, y, w, h);
        break;
    case Settings::StereoRenderOption::CardboardVR:
        DrawScreenQuad(frame, layout, left, left, x, y, w, h);
        DrawScreenQuad(frame, layout, right, right,
                       x - 2.0f * layout.cardboard.user_x_shift + half, y, w, h);
        break;
    case Settings::StereoRenderOption::Anaglyph:
    case Settings::StereoRenderOption::Interlaced:
        DrawScreenQuad(frame, layout, left, right, x, y, w, h);
        break;
    case Settings::StereoRenderOption::ReverseInterlaced:
        DrawScreenQuad(frame, layout, right, left, x, y, w, h);
        break;
    }
}

void RendererDeko3D::DrawQuad(FrameContext& frame, u32 image_slot, u32 right_image_slot,
                              u32 sampler_slot, const std::array<float, 16>& vertices) {
    static_assert(sizeof(vertices) == 4 * sizeof(PresentVertex));
    frame.vertex_offset = AlignUp(frame.vertex_offset, static_cast<u32>(sizeof(PresentVertex)));
    if (frame.vertex_offset + sizeof(vertices) > VertexMemorySize) {
        frame.vertex_offset = 0;
    }
    std::memcpy(static_cast<u8*>(dkMemBlockGetCpuAddr(frame.vertex_memblock)) + frame.vertex_offset,
                vertices.data(), sizeof(vertices));
    const DkGpuAddr vertex_addr =
        dkMemBlockGetGpuAddr(frame.vertex_memblock) + frame.vertex_offset;
    frame.vertex_offset += sizeof(vertices);

    const std::array<DkResHandle, 2> handles = {
        dkMakeTextureHandle(image_slot, sampler_slot),
        dkMakeTextureHandle(right_image_slot, sampler_slot),
    };
    dkCmdBufBindTextures(frame.cmdbuf, DkStage_Fragment, 0, handles.data(), handles.size());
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
        LOG_WARNING(Render, DEKO3D_NAME ": overlay needs {} bytes, out of space", bytes);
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

void RendererDeko3D::BindOverlayState(FrameContext& frame) {
    DkColorState color_state;
    dkColorStateDefaults(&color_state);
    dkColorStateSetBlendEnable(&color_state, 0, true);
    dkCmdBufBindColorState(frame.cmdbuf, &color_state);

    const DkShader* shaders[2] = {&overlay_vsh, &overlay_fsh};
    dkCmdBufBindShaders(frame.cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
    const DkResHandle font_handle = dkMakeTextureHandle(FontImageSlot, LinearSampler);
    dkCmdBufBindTextures(frame.cmdbuf, DkStage_Fragment, 0, &font_handle, 1);
    dkCmdBufBindUniformBuffer(frame.cmdbuf, DkStage_Fragment, 0,
                              dkMemBlockGetGpuAddr(frame.overlay_memblock), OverlayUniformSize);
    frame.overlay_offset = std::max(frame.overlay_offset, OverlayUniformSize);
}

void RendererDeko3D::DrawCursor(FrameContext& frame, const Layout::FramebufferLayout& layout) {
    const auto cursor = render_window.GetCursorInfo();
    if (!cursor.visible || !overlay_font_ok) {
        return;
    }

    const auto& window_layout = render_window.GetFramebufferLayout();
    const float scale =
        static_cast<float>(layout.width) / static_cast<float>(window_layout.width);

    const float buf_w = static_cast<float>(layout.width);
    const float buf_h = static_cast<float>(layout.height);
    const auto& screen = layout.bottom_screen;
    const float cy = (screen.top + cursor.projected_y * scale) / buf_h * 2.0f - 1.0f;
    const float ratio = static_cast<float>(screen.GetHeight()) / 30.0f;
    const float rw = ratio / buf_w;
    const float rh = ratio / buf_h;
    const float bt = screen.top / buf_h * 2.0f - 1.0f;
    const float bb = screen.bottom / buf_h * 2.0f - 1.0f;

    VideoCore::OverlayGeometry geometry;
    const auto add_quad = [&geometry](float left, float top, float right, float bottom) {
        for (const auto& [x, y] : {std::pair{left, top}, std::pair{right, top},
                                   std::pair{right, bottom}, std::pair{left, top},
                                   std::pair{right, bottom}, std::pair{left, bottom}}) {
            geometry.vertices.insert(geometry.vertices.end(),
                                     {x, y, Vulkan::OverlayFont::kWhiteU,
                                      Vulkan::OverlayFont::kWhiteV});
        }
    };
    const auto add_crosshair = [&](float offset) {
        const float cx =
            (screen.left + cursor.projected_x * scale + offset) / buf_w * 2.0f - 1.0f;
        const float bl = (screen.left + offset) / buf_w * 2.0f - 1.0f;
        const float br = (screen.right + offset) / buf_w * 2.0f - 1.0f;
        add_quad(std::max(cx - rw / 5.0f, bl), std::max(cy - rh, bt),
                 std::min(cx + rw / 5.0f, br), std::min(cy + rh, bb));
        add_quad(std::max(cx - rw, bl), std::max(cy - rh / 5.0f, bt), std::min(cx + rw, br),
                 std::min(cy + rh / 5.0f, bb));
    };
    add_crosshair(0.0f);
    if (layout.render_3d_mode == Settings::StereoRenderOption::CardboardVR) {
        add_crosshair(layout.width / 2.0f - 2.0f * layout.cardboard.user_x_shift);
    }
    geometry.batches.push_back(
        {{1.0f, 1.0f, 1.0f, 1.0f}, 0, static_cast<u32>(geometry.vertices.size() / 4)});

    BindOverlayState(frame);
    DkBlendState blend_state;
    dkBlendStateDefaults(&blend_state);
    dkBlendStateSetFactors(&blend_state, DkBlendFactor_InvDstColor, DkBlendFactor_InvSrcColor,
                           DkBlendFactor_One, DkBlendFactor_Zero);
    dkCmdBufBindBlendStates(frame.cmdbuf, 0, &blend_state, 1);
    DrawOverlay(frame, geometry);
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

    BindOverlayState(frame);
    DkBlendState blend_state;
    dkBlendStateDefaults(&blend_state);
    dkBlendStateSetFactors(&blend_state, DkBlendFactor_SrcAlpha, DkBlendFactor_InvSrcAlpha,
                           DkBlendFactor_One, DkBlendFactor_InvSrcAlpha);
    dkCmdBufBindBlendStates(frame.cmdbuf, 0, &blend_state, 1);

    for (const auto& overlay : overlays) {
        DrawOverlay(frame, overlay);
    }
}

void RendererDeko3D::PushPresentDescriptors(FrameContext& frame) {
    for (u32 i = 0; i < NumScreens; ++i) {
        if (frame.screens[i].valid) {
            dkCmdBufPushData(frame.cmdbuf,
                             frame.image_descriptor_set + i * sizeof(DkImageDescriptor),
                             &frame.screens[i].present_descriptor, sizeof(DkImageDescriptor));
        }
    }
    if (overlay_font_ok) {
        dkCmdBufPushData(frame.cmdbuf,
                         frame.image_descriptor_set + FontImageSlot * sizeof(DkImageDescriptor),
                         &overlay_font_descriptor, sizeof(DkImageDescriptor));
    }
}

void RendererDeko3D::BindPresentState(FrameContext& frame) {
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
    dkCmdBufBindImageDescriptorSet(frame.cmdbuf, frame.image_descriptor_set, NumImageDescriptors);
    dkCmdBufBindSamplerDescriptorSet(frame.cmdbuf, frame.sampler_descriptor_set, NumSamplers);

    static const DkVtxAttribState attribs[2] = {
        {0, 0, offsetof(PresentVertex, position), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(PresentVertex, tex_coord), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
    };
    static const DkVtxBufferState buffer_state = {sizeof(PresentVertex), 0};
    dkCmdBufBindVtxAttribState(frame.cmdbuf, attribs, 2);
    dkCmdBufBindVtxBufferState(frame.cmdbuf, &buffer_state, 1);
}

void RendererDeko3D::BeginTarget(FrameContext& frame, const DkImage& image, u32 width, u32 height) {
    DkImageView target_view;
    dkImageViewDefaults(&target_view, &image);
    dkCmdBufBindRenderTarget(frame.cmdbuf, &target_view, nullptr);

    const DkViewport viewport = {0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
                                 0.0f, 1.0f};
    const DkScissor scissor = {0, 0, width, height};
    dkCmdBufSetViewports(frame.cmdbuf, 0, &viewport, 1);
    SetClipSpaceYDown(frame.cmdbuf);
    dkCmdBufSetScissors(frame.cmdbuf, 0, &scissor, 1);
}

void RendererDeko3D::DrawScreens(FrameContext& frame, const Layout::FramebufferLayout& layout) {
    const bool anaglyph = layout.render_3d_mode == Settings::StereoRenderOption::Anaglyph;
    const bool interlaced =
        layout.render_3d_mode == Settings::StereoRenderOption::Interlaced ||
        layout.render_3d_mode == Settings::StereoRenderOption::ReverseInterlaced;
    if (anaglyph || interlaced) {
        const DkShader* shaders[2] = {&present_vsh, anaglyph ? &anaglyph_fsh : &interlaced_fsh};
        dkCmdBufBindShaders(frame.cmdbuf, DkStageFlag_GraphicsMask, shaders, 2);
    }

    bool blending = false;
    const auto set_opacity = [&frame, &blending](float alpha) {
        if (alpha >= 1.0f && !blending) {
            return;
        }
        DkColorState color_state;
        dkColorStateDefaults(&color_state);
        DkBlendState blend_state;
        dkBlendStateDefaults(&blend_state);
        blending = alpha < 1.0f;
        if (blending) {
            dkColorStateSetBlendEnable(&color_state, 0, true);
            dkBlendStateSetFactors(&blend_state, DkBlendFactor_ConstAlpha,
                                   DkBlendFactor_InvConstAlpha, DkBlendFactor_ConstAlpha,
                                   DkBlendFactor_InvConstAlpha);
        }
        dkCmdBufBindColorState(frame.cmdbuf, &color_state);
        dkCmdBufBindBlendStates(frame.cmdbuf, 0, &blend_state, 1);
        if (blending) {
            dkCmdBufSetBlendConst(frame.cmdbuf, 0.0f, 0.0f, 0.0f, alpha);
        }
    };

    if (!Settings::values.swap_screen.GetValue()) {
        set_opacity(layout.top_opacity);
        DrawScreen(frame, layout, false, layout.top_screen);
        set_opacity(layout.bottom_opacity);
        DrawScreen(frame, layout, true, layout.bottom_screen);
    } else {
        set_opacity(layout.bottom_opacity);
        DrawScreen(frame, layout, true, layout.bottom_screen);
        set_opacity(layout.top_opacity);
        DrawScreen(frame, layout, false, layout.top_screen);
    }
    if (layout.additional_screen_enabled) {
        DrawScreen(frame, layout, layout.additional_screen_is_bottom, layout.additional_screen);
    }
    DrawCursor(frame, layout);
}

void RendererDeko3D::SubmitFrameCommands(FrameContext& frame) {
    if (!submitted_this_frame) {
        if (runtime) {
            runtime->GetScheduler().Flush();
        }
        submitted_this_frame = true;
    }
    dkQueueSubmitCommands(queue, dkCmdBufFinishList(frame.cmdbuf));
}

void RendererDeko3D::FinishPresent(FrameContext& frame, int slot) {
    SubmitFrameCommands(frame);
    const u32 wanted_interval = Settings::values.use_vsync.GetValue() ? 1 : 0;
    if (!high_refresh_requested && wanted_interval != swap_interval) {
        swap_interval = wanted_interval;
        dkSwapchainSetSwapInterval(swapchain, swap_interval);
    }
    dkQueuePresentImage(queue, swapchain, slot);
}

void RendererDeko3D::Present(FrameContext& frame) {
#ifdef ENABLE_LSFG
    if (PresentGenerated(frame)) {
        return;
    }
#endif

    const int slot = dkQueueAcquireImage(queue, swapchain);
    BeginTarget(frame, framebuffers[slot], fb_width, fb_height);
    ClearToBackground(frame.cmdbuf);

    if (shaders_ok) {
        // Make sure the uploads and descriptor writes are visible to the sampler before drawing.
        PushPresentDescriptors(frame);
        dkCmdBufBarrier(frame.cmdbuf, DkBarrier_Full,
                        DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
        BindPresentState(frame);
        DrawScreens(frame, render_window.GetFramebufferLayout());
        if (overlay_font_ok) {
            DrawOverlays(frame);
        }
    }

    FinishPresent(frame, slot);
}

#ifdef ENABLE_LSFG
#ifdef __SWITCH2__
void RendererDeko3D::UpdateRefreshRequest() {
    const bool want = Settings::values.use_frame_generation.GetValue();
    const bool vsync = Settings::values.use_vsync.GetValue();
    if (want != high_refresh_wanted) {
        high_refresh_wanted = want;
        high_refresh_requested = SetHighRefreshRequested(want, vsync) && want;
        if (!want) {
            swap_interval = vsync ? 1 : 0;
        }
    }
    VideoCore::SetDisplayRefreshHz(high_refresh_requested ? QueryPresentRateHz() : 0.0);
}
#endif

bool RendererDeko3D::PresentGenerated(FrameContext& frame) {
    using VideoCore::FrameGenerationState;

#ifdef __SWITCH2__
    UpdateRefreshRequest();
#endif

    VideoCore::FrameGenerationDecision decision = VideoCore::UpdateFrameGenerationGate();
    if (decision.state == FrameGenerationState::Off) {
        if (frame_generator) {
            frame_generator->ResetHistory();
            frame_generator->ClearFailures();
        }
        VideoCore::PublishFrameGenerationDecision(decision);
        return false;
    }
    if (!shaders_ok) {
        VideoCore::PublishFrameGenerationDecision({FrameGenerationState::Unavailable, 0});
        return false;
    }

    if (!frame_generator) {
        frame_generator = std::make_unique<FrameGenerator>(device, queue, NumFramesInFlight);
    }
    switch (frame_generator->Load(Settings::values.frame_generation_performance_mode.GetValue())) {
    case FrameGenerator::Status::Failed:
        decision = {FrameGenerationState::Unavailable, 0};
        break;
    case FrameGenerator::Status::Loading:
        decision = {FrameGenerationState::Preparing, 0};
        break;
    case FrameGenerator::Status::Ready:
        break;
    }

    // The fg input comes straight from the buffer so that time isn't wasted upscaling borders or logging
    const auto compose = VideoCore::ScaleLayoutToNative(render_window.GetFramebufferLayout(), 1);
    const u32 generated_frames = decision.multiplier - 1;
    if (decision.state == FrameGenerationState::Active) {
        EnsureComposeTarget(compose.width, compose.height);
        if (!frame_generator->Configure(compose.width, compose.height, generated_frames,
                                        Settings::values.frame_generation_flow_scale.GetValue())) {
            decision = {FrameGenerationState::Unavailable, 0};
        }
    }
    VideoCore::PublishFrameGenerationDecision(decision);
    if (decision.state != FrameGenerationState::Active) {
        frame_generator->ResetHistory();
        return false;
    }

    const auto push_image = [&frame](u32 slot, const DkImage& image) {
        DkImageView view;
        dkImageViewDefaults(&view, &image);
        DkImageDescriptor descriptor;
        dkImageDescriptorInitialize(&descriptor, &view, false, false);
        dkCmdBufPushData(frame.cmdbuf, frame.image_descriptor_set + slot * sizeof(descriptor),
                         &descriptor, sizeof(descriptor));
    };
    PushPresentDescriptors(frame);
    push_image(FgRealImageSlot, compose_image);
    for (u32 i = 0; i < generated_frames; ++i) {
        push_image(FgGeneratedImageSlot + i, frame_generator->Generated(i));
    }
    dkCmdBufBarrier(frame.cmdbuf, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    BeginTarget(frame, compose_image, compose.width, compose.height);
    ClearToBackground(frame.cmdbuf);
    BindPresentState(frame);
    DrawScreens(frame, compose);

    dkCmdBufBarrier(frame.cmdbuf, DkBarrier_Fragments, 0);
    DkImageView compose_view;
    DkImageView source_view;
    dkImageViewDefaults(&compose_view, &compose_image);
    dkImageViewDefaults(&source_view, &frame_generator->NextSource());
    const DkImageRect rect = {0, 0, 0, compose.width, compose.height, 1};
    dkCmdBufCopyImage(frame.cmdbuf, &compose_view, &rect, &source_view, &rect, 0);
    SubmitFrameCommands(frame);

    DkCmdList chain = 0;
    const u32 presentable = frame_generator->Record(frame_index, chain);
    if (chain != 0) {
        dkQueueSubmitCommands(queue, chain);
    }

    dkCmdBufBarrier(frame.cmdbuf, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    static constexpr std::array<float, 16> FullTarget = {
        -1.0f, -1.0f, 0.0f, 0.0f, 1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f, 1.0f,  0.0f, 1.0f, 1.0f, 1.0f,  1.0f, 1.0f,
    };
    const auto present_image = [&](u32 image_slot) {
        const int slot = dkQueueAcquireImage(queue, swapchain);
        BeginTarget(frame, framebuffers[slot], fb_width, fb_height);
        BindPresentState(frame);
        DrawQuad(frame, image_slot, image_slot, LinearSampler, FullTarget);
        if (overlay_font_ok) {
            DrawOverlays(frame);
        }
        FinishPresent(frame, slot);
    };
    for (u32 i = 0; i < presentable; ++i) {
        present_image(FgGeneratedImageSlot + i);
    }
    present_image(FgRealImageSlot);
    return true;
}

void RendererDeko3D::EnsureComposeTarget(u32 width, u32 height) {
    if (compose_memblock != nullptr && width == compose_width && height == compose_height) {
        return;
    }
    dkQueueWaitIdle(queue);
    DestroyComposeTarget();

    DkImageLayoutMaker layout_maker;
    dkImageLayoutMakerDefaults(&layout_maker, device);
    layout_maker.flags = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
    layout_maker.format = DkImageFormat_RGBA8_Unorm;
    layout_maker.dimensions[0] = width;
    layout_maker.dimensions[1] = height;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &layout_maker);

    DkMemBlockMaker memblock_maker;
    dkMemBlockMakerDefaults(
        &memblock_maker, device,
        AlignUp(static_cast<u32>(dkImageLayoutGetSize(&layout)), DK_MEMBLOCK_ALIGNMENT));
    memblock_maker.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    compose_memblock = dkMemBlockCreate(&memblock_maker);
    dkImageInitialize(&compose_image, &layout, compose_memblock, 0);
    compose_width = width;
    compose_height = height;
}

void RendererDeko3D::DestroyComposeTarget() {
    if (compose_memblock != nullptr) {
        dkMemBlockDestroy(compose_memblock);
        compose_memblock = nullptr;
    }
    compose_width = 0;
    compose_height = 0;
}
#endif

void RendererDeko3D::SwapBuffers() {
    if (!initialized) {
        EndFrame();
        return;
    }

    const bool display_changed = UpdateDisplayMode();

    if (rasterizer) {
        rasterizer->TickFrame();
    }

    bool skip_duplicates = Settings::values.use_skip_duplicate_frames.GetValue();
#ifdef ENABLE_LSFG
    skip_duplicates |= Settings::values.use_frame_generation.GetValue();
#endif
    if (skip_duplicates && !display_changed && !Core::PerfStats::game_frames_updated) {
        runtime->GetScheduler().Flush();
        EndFrame();
        return;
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
    submitted_this_frame = false;

    PrepareScreens(frame);
    Present(frame);
    dkQueueSignalFence(queue, &frame.fence, false);
    frame.fence_pending = true;
    Core::PerfStats::game_frames_updated = false;
    EndFrame();
}

void RendererDeko3D::TryPresent(int, bool) {
}

void RendererDeko3D::ExitDeko3D() {
    if (queue != nullptr) {
        dkQueueWaitIdle(queue);
    }
#ifdef ENABLE_LSFG
    frame_generator.reset();
    DestroyComposeTarget();
    if (high_refresh_requested) {
        SetHighRefreshRequested(false, Settings::values.use_vsync.GetValue());
        high_refresh_requested = false;
        VideoCore::SetDisplayRefreshHz(0.0);
    }
#endif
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
