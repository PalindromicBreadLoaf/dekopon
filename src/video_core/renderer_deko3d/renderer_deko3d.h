// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include "common/math_util.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_deko3d/dk_common.h"
#include "video_core/renderer_deko3d/dk_rasterizer.h"
#include "video_core/renderer_deko3d/dk_texture_runtime.h"
#ifdef ENABLE_LSFG
#include "video_core/renderer_deko3d/dk_lsfg.h"
#endif

namespace Core {
class System;
}

namespace Layout {
struct FramebufferLayout;
}

namespace VideoCore {
struct OverlayGeometry;
}

namespace Pica {
enum class PixelFormat : u32;
struct FramebufferConfig;
union ColorFill;
class PicaCore;
} // namespace Pica

namespace Deko3D {

/// Backing for one 3DS screen
struct ScreenTexture {
    DkMemBlock memblock = nullptr;
    DkImage image{};
    DkImageDescriptor descriptor{};
    u32 width = 0;
    u32 height = 0;
    u32 format = 0; // DkImageFormat of the backing image
    bool reversed = false; // Bytes are A,B,G,R and are swizzled back when sampled
    bool valid = false;
    DkImageDescriptor present_descriptor{};
    float u_top = 1.0f;
    float u_bottom = 0.0f;
    float v_left = 0.0f;
    float v_right = 1.0f;
};

/**
 * Native Deko3D backend
 */
class RendererDeko3D : public VideoCore::RendererBase {
public:
    explicit RendererDeko3D(Core::System& system, Pica::PicaCore& pica, Frontend::EmuWindow& window,
                            Frontend::EmuWindow* secondary_window);
    ~RendererDeko3D() override;

    [[nodiscard]] VideoCore::RasterizerInterface* Rasterizer() override {
        return rasterizer.get();
    }

    void SwapBuffers() override;
    void TryPresent(int timeout_ms, bool is_secondary) override;
    /// Lays out for the swapchain, which this renderer sizes itself.
    void UpdateCurrentFramebufferLayout(bool is_portrait_mode) override;

    static constexpr unsigned NumFramebuffers = 3;
    // How many frames' worth of CPU-written GPU resources may be in flight at once.
    static constexpr unsigned NumFramesInFlight = 2;
    static constexpr unsigned NumScreens = 3;

private:
    /// Per-frame GPU resources
    struct FrameContext {
        DkMemBlock cmdbuf_memblock = nullptr;
        DkCmdBuf cmdbuf = nullptr;

        DkMemBlock staging_memblock = nullptr;
        u32 staging_offset = 0;
        DkMemBlock vertex_memblock = nullptr;
        u32 vertex_offset = 0;
        DkMemBlock overlay_memblock = nullptr;
        u32 overlay_offset = 0;

        DkMemBlock descriptor_memblock = nullptr;
        DkGpuAddr image_descriptor_set = 0;
        DkGpuAddr sampler_descriptor_set = 0;

        std::array<ScreenTexture, NumScreens> screens{};

        DkFence fence{};
        bool fence_pending = false;
    };

    /// Brings up the device/queue/swapchain/command-buffer/shaders.
    void InitDeko3D(void* native_window);
    /// Tears everything down in reverse order.
    void ExitDeko3D();
    /// (Re)creates the swapchain and its framebuffers at the given size.
    void CreateSwapchain(void* native_window, u32 width, u32 height);
    /// Destroys the swapchain and framebuffer memory.
    void DestroySwapchain();
    /// Reacts to a dock/undock by resizing the swapchain and the window layout.
    bool UpdateDisplayMode();
    /// Loads the precompiled present shaders from romfs.
    bool LoadShaders();
    /// Records the immutable sampler descriptors into every frame context.
    void SetupSamplers();
    /// Uploads the overlay font atlas the FPS counter for quick menu
    void CreateOverlayFont();

    /// Pulls the current framebuffers from guest memory into the screen textures.
    void PrepareScreens(FrameContext& frame);
    /// (Re)allocates a screen texture's backing image for the given dimensions.
    void ConfigureScreenTexture(ScreenTexture& screen, u32 width, u32 height, u32 format,
                                bool reversed);
    /// Decodes one framebuffer from guest memory and copies it into the screen image.
    void UploadScreen(FrameContext& frame, ScreenTexture& screen,
                      const Pica::FramebufferConfig& framebuffer, PAddr framebuffer_addr,
                      const Pica::ColorFill& color_fill);

    /// Acquires a swapchain image, draws the screens, submits, and presents.
    void Present(FrameContext& frame);
    /// Pushes the screen and font descriptors and makes them visible to the sampler.
    void PushPresentDescriptors(FrameContext& frame);

    void BindPresentState(FrameContext& frame);
    /// Binds an image as the render target and covers it with the viewport and scissor.
    void BeginTarget(FrameContext& frame, const DkImage& image, u32 width, u32 height);
    void DrawScreens(FrameContext& frame, const Layout::FramebufferLayout& layout);
    void DrawScreen(FrameContext& frame, const Layout::FramebufferLayout& layout, bool bottom,
                    const Common::Rectangle<u32>& rect);
    void DrawScreenQuad(FrameContext& frame, const Layout::FramebufferLayout& layout, u32 left,
                        u32 right, float x, float y, float w, float h);
    void DrawQuad(FrameContext& frame, u32 image_slot, u32 right_image_slot, u32 sampler_slot,
                  const std::array<float, 16>& vertices);
    void DrawCursor(FrameContext& frame, const Layout::FramebufferLayout& layout);
    void BindOverlayState(FrameContext& frame);
    void SubmitFrameCommands(FrameContext& frame);
    void FinishPresent(FrameContext& frame, int slot);
    /// Records the FPS counter, shader notice, toast, and quick menu over the screens.
    void DrawOverlays(FrameContext& frame);
    void DrawOverlay(FrameContext& frame, const VideoCore::OverlayGeometry& geometry);

#ifdef ENABLE_LSFG
    /// Runs the frame through the interpolation chain and presents the generated frames before
    /// it.
    bool PresentGenerated(FrameContext& frame);
#ifdef __SWITCH2__
    void UpdateRefreshRequest();
#endif
    /// (Re)creates the image the screens are composed into for the chain.
    void EnsureComposeTarget(u32 width, u32 height);
    void DestroyComposeTarget();
#endif

private:
    Pica::PicaCore& pica;
    std::unique_ptr<TextureRuntime> runtime;
    std::unique_ptr<RasterizerDeko3D> rasterizer;

    bool initialized = false;
    void* native_window = nullptr;
    u32 fb_width = 1280;
    u32 fb_height = 720;

    DkDevice device = nullptr;
    DkQueue queue = nullptr;

    DkMemBlock fb_memblock = nullptr;
    std::array<DkImage, NumFramebuffers> framebuffers{};
    DkSwapchain swapchain = nullptr;
    u32 swap_interval = 1;
    bool high_refresh_wanted = false;
    bool high_refresh_requested = false;

    DkMemBlock code_memblock = nullptr;
    DkShader present_vsh{};
    DkShader present_fsh{};
    DkShader anaglyph_fsh{};
    DkShader interlaced_fsh{};
    DkShader overlay_vsh{};
    DkShader overlay_fsh{};
    bool shaders_ok = false;

    DkMemBlock overlay_font_memblock = nullptr;
    DkImage overlay_font_image{};
    DkImageDescriptor overlay_font_descriptor{};
    bool overlay_font_ok = false;
    float overlay_game_fps = 0.0f;
    std::chrono::steady_clock::time_point overlay_last_update{};
    std::chrono::steady_clock::time_point shader_notice_until{};

    std::array<FrameContext, NumFramesInFlight> frames{};
    u32 frame_index = 0;
    bool submitted_this_frame = false;

#ifdef ENABLE_LSFG
    std::unique_ptr<FrameGenerator> frame_generator;
    DkMemBlock compose_memblock = nullptr;
    DkImage compose_image{};
    u32 compose_width = 0;
    u32 compose_height = 0;
#endif
};

} // namespace Deko3D
