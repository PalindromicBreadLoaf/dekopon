// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <optional>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <deko3d.h>
#include "video_core/rasterizer_accelerated.h"
#include "video_core/pica/regs_lighting.h"
#include "video_core/renderer_deko3d/dk_disk_cache.h"
#include "video_core/renderer_deko3d/dk_shader_worker.h"
#include "video_core/renderer_deko3d/dk_scheduler.h"
#include "video_core/renderer_deko3d/dk_shader.h"
#include "video_core/renderer_deko3d/dk_texture_runtime.h"

namespace Memory {
class MemorySystem;
}

namespace Pica {
class PicaCore;
struct FramebufferConfig;
}

namespace Pica::Shader {
struct FSConfig;
}

namespace VideoCore {
class CustomTexManager;
class RendererBase;
} // namespace VideoCore

namespace Deko3D {

// deko3d rasterizer.
class RasterizerDeko3D : public VideoCore::RasterizerAccelerated {
public:
    explicit RasterizerDeko3D(Memory::MemorySystem& memory, Pica::PicaCore& pica,
                              VideoCore::CustomTexManager& custom_tex_manager,
                              VideoCore::RendererBase& renderer, DkDevice device, DkQueue queue,
                              TextureRuntime& runtime);
    ~RasterizerDeko3D() override;

    void TickFrame();
    void BeginCommandList() override;

    void LoadDefaultDiskResources(const std::atomic_bool& stop_loading,
                                  const VideoCore::DiskResourceLoadCallback& callback) override;
    void SwitchDiskResources(u64 title_id) override;

    void DrawTriangles() override;
    bool AccelerateDrawBatch(bool is_indexed) override;
    bool AccelerateDisplayTransfer(const Pica::DisplayTransferConfig& config) override {
        return res_cache.AccelerateDisplayTransfer(config);
    }
    bool AccelerateTextureCopy(const Pica::DisplayTransferConfig& config) override {
        return res_cache.AccelerateTextureCopy(config);
    }
    bool AccelerateFill(const Pica::MemoryFillConfig& config) override {
        return res_cache.AccelerateFill(config);
    }
    void FlushAll() override;
    void FlushRegion(PAddr addr, u32 size) override;
    bool MayHaveDirtyData(PAddr addr, u32 size) const override;
    void InvalidateRegion(PAddr addr, u32 size) override;
    void FlushAndInvalidateRegion(PAddr addr, u32 size) override;
    void ClearAll(bool flush) override;

    struct DisplaySource {
        DkImageDescriptor descriptor;
        float u_top;
        float u_bottom;
        float v_left;
        float v_right;
    };
    bool AccelerateDisplay(const Pica::FramebufferConfig& config, PAddr framebuffer_addr,
                           DisplaySource& out);

private:
    /// A CPU-visible buffer handed out in fenced/aligned slices.
    struct StreamBuffer {
        DkMemBlock memblock = nullptr;
        u8* cpu_addr = nullptr;
        DkGpuAddr gpu_addr = 0;
        u32 size = 0;
        FencedRing ring;

        void Create(DkDevice device, Scheduler& scheduler, u32 bytes);
        void Destroy();
    };

    void LoadUberShader();
    void CreateNullResources();

    /// Returns the specialised fragment shader for the current PICA state.
    const DkShader* GetFragmentShader();
    [[nodiscard]] bool UsesCustomNormal() const;
    /// Decompiles the current PICA vertex shader to a DKSH.
    const DkShader* GetVertexShader();
    /// Compiles a cached shader whose binary is missing or out of date.
    void CompileCachedInput(const ShaderDiskCache::Entry& input);
    const DkShader* InstallShader(ShaderCompiler::Stage stage, u64 hash, u64 source_hash,
                                  const std::optional<std::vector<u8>>& dksh);
    /// Installs whatever the worker has finished.
    const DkShader* CollectShaders(
        const std::unordered_map<u64, std::optional<DkShader>>& wanted_map, u64 wanted_hash);
    /// Bump-allocates a DKSH blob into the code arena and initialises `out`.
    bool UploadShaderCode(const std::vector<u8>& dksh, DkShader& out);
    void LoadDiskCache(u64 program_id, const std::atomic_bool& stop_loading,
                       const VideoCore::DiskResourceLoadCallback& callback);

    /// Streams the raw PICA vertex arrays and builds the deko3d attribute/buffer state.
    bool SetupVertexArray();
    /// Assigns fixed/default values to attributes not sourced from a loader.
    void SetupFixedAttribs();
    /// Streams the index array for an accelerated indexed draw.
    bool SetupIndexArray();

    /// Records the immutable LUT buffer-texture and sampler descriptors once.
    void SetupStaticDescriptors();

    /// Syncs state, binds the shaders and issues the batch.
    void Draw(bool accelerate, bool is_indexed);
    /// Fills the fixed-function state objects from PICA registers.
    void SyncFixedState();
    void SyncDepthRange();
    /// Resolves texture units against the cache.
    void PrepareTextureUnits();
    const Surface& GetTextureCube(const Pica::TexturingRegs::FullTextureConfig& texture);
    void PrepareShadowTexture(const Pica::TexturingRegs::FullTextureConfig& texture);
    void SetShadowImage(u32 index, const DkImage* image);
    /// Streams whichever of the vs_pica/vs_data/fs_data blocks changed.
    void UploadUniforms(bool accelerate);
    /// Assigns descriptor slots to the texture units, writing only the ones that changed.
    bool UpdateTextureDescriptors();
    /// Returns the sampler descriptor slot for `sampler`, writing it on first use.
    u32 SamplerSlot(const DkSamplerDescriptor& sampler, bool& written);
    /// Re-tags data that later draws keep reading with the tick being recorded.
    void TouchPersistentData();
    /// Forgets every cached bind.
    void InvalidateBoundState();
    /// Streams the lighting/fog and proctex LUTs into the texel buffers.
    void SyncAndUploadLUTs();
    void SyncAndUploadLUTsLF();

    /// Reserves `bytes` of `buf`.
    u8* MapStream(StreamBuffer& buf, u32 bytes, u32 alignment, u32& out_offset,
                  bool* out_wrapped = nullptr);

private:
    DkDevice device;
    DkQueue queue;
    TextureRuntime& runtime;
    Scheduler& scheduler;
    RasterizerCache res_cache;

    DkMemBlock code_memblock = nullptr;
    DkShader uber_vsh{};
    DkShader uber_fsh{};
    bool shaders_ok = false;

    bool depth_from_viewport = false;
    float viewport_near = 0.0f;
    float viewport_far = 1.0f;
    std::unordered_map<u64, u64> fragment_keys;
    std::unordered_map<u64, std::optional<DkShader>> fragment_shaders;
    std::unordered_map<u64, u64> vertex_sources;
    std::unordered_map<u64, std::optional<DkShader>> vertex_shaders;
    std::unordered_set<u64> pending_fragment_shaders;
    std::unordered_set<u64> pending_vertex_shaders;
    bool spirv_fragment_shaders = false;
    bool async_fragment_shaders = false;
    bool async_vertex_shaders = false;
    std::unique_ptr<ShaderWorker> shader_worker;
    ShaderDiskCache disk_cache;
    std::vector<DkMemBlock> shader_code_arena;
    DkMemBlock shader_code_block = nullptr;
    u32 shader_code_capacity = 0;
    u32 shader_code_head = 0;

    // Accelerated draw scratch state
    static constexpr u32 MaxVertexBindings = 16;

    struct TextureUnitRefs {
        const DkImage* image = nullptr;
        DkImageDescriptor descriptor{};
        DkSamplerDescriptor sampler{};
    };
    std::array<TextureUnitRefs, 3> texture_units{};
    // Normal map of a custom material.
    TextureUnitRefs normal_map{};
    // Shadow texture faces px, nx, py, ny, pz, nz, and the shadow buffer.
    static constexpr u32 NumShadowImages = 7;
    static constexpr u32 ShadowBufferImage = 6;
    std::array<const DkImage*, NumShadowImages> shadow_images{};
    std::array<DkImageDescriptor, NumShadowImages> shadow_descriptors{};
    bool last_draw_shadow = false;
    VertexArrayInfo vertex_info{};
    const DkShader* accel_vsh = nullptr;
    DkPrimitive accel_topology = DkPrimitive_Triangles;
    std::array<DkVtxAttribState, 16> accel_attribs{};
    std::array<DkVtxBufferState, MaxVertexBindings> accel_buffers{};
    std::array<DkGpuAddr, MaxVertexBindings> accel_buffer_addrs{};
    std::array<u32, MaxVertexBindings> accel_buffer_sizes{};
    std::array<bool, 16> accel_enabled_attribs{};
    u32 accel_binding_count = 0;

    struct VertexCopy {
        u64 key;
        u32 epoch;
        u32 offset;
        u64 hash;
    };
    std::array<VertexCopy, 256> vertex_copies{};
    u32 vertex_epoch = 1;
    DkGpuAddr accel_index_addr = 0;
    DkIdxFormat accel_index_format = DkIdxFormat_Uint16;

    StreamBuffer stream_buffer;     /// Vertex data
    StreamBuffer uniform_buffer;    /// fs_config / vs_data / fs_data
    StreamBuffer texture_buffer;    /// proctex LUTs
    StreamBuffer texture_lf_buffer; /// lighting + fog LUTs

    // Image descriptor slots
    static constexpr u32 NullImageSlot = 0;
    static constexpr u32 LutLfImageSlot = 1;
    static constexpr u32 LutRgImageSlot = 2;
    static constexpr u32 LutRgbaImageSlot = 3;
    static constexpr u32 NullCubeImageSlot = 4;
    static constexpr u32 FirstDynamicImageSlot = 8;
    static constexpr u32 NumImageDescriptors = 8192;
    // Sampler slots
    static constexpr u32 GenericSampler = 0;
    static constexpr u32 NumSamplerDescriptors = 4096;

    DkMemBlock descriptor_memblock = nullptr;
    DkGpuAddr image_descriptor_set = 0;
    DkGpuAddr sampler_descriptor_set = 0;
    DkImageDescriptor* image_descriptors = nullptr;
    DkSamplerDescriptor* sampler_descriptors = nullptr;
    FencedRing image_slot_ring;
    using SamplerKey = std::array<u64, sizeof(DkSamplerDescriptor) / sizeof(u64)>;
    struct SamplerKeyHash {
        std::size_t operator()(const SamplerKey& key) const noexcept {
            u64 hash = 0;
            for (const u64 word : key) {
                hash = (hash ^ word) * 0x100000001B3ULL;
            }
            return static_cast<std::size_t>(hash);
        }
    };
    std::unordered_map<SamplerKey, u32, SamplerKeyHash> sampler_slots;
    u32 next_sampler_slot = GenericSampler + 1;

    struct UnitBinding {
        DkImageDescriptor descriptor{};
        u32 image_slot = NullImageSlot;
        u32 sampler_slot = GenericSampler;
        bool valid = false;
    };
    static constexpr u32 NormalMapBinding = 3 + NumShadowImages;
    std::array<UnitBinding, NormalMapBinding + 1> unit_bindings{};

    DkGpuAddr vs_pica_addr = 0;
    DkGpuAddr vs_data_addr = 0;
    DkGpuAddr fs_data_addr = 0;
    static constexpr u32 NoOffset = ~0u;
    std::array<u32, 3> uniform_offsets{NoOffset, NoOffset, NoOffset};
    std::array<u32, Pica::LightingRegs::NumLightingSampler + 1> lut_lf_offsets = [] {
        std::array<u32, Pica::LightingRegs::NumLightingSampler + 1> offsets;
        offsets.fill(NoOffset);
        return offsets;
    }();
    std::array<u32, 5> lut_offsets{NoOffset, NoOffset, NoOffset, NoOffset, NoOffset};
    bool uniforms_stale = true;
    u64 touched_tick = 0;

    // Last state recorded
    u64 bound_generation = 0;

    std::optional<DkImage> bound_color;
    std::optional<DkImage> bound_depth;
    const DkShader* bound_vsh = nullptr;
    const DkShader* bound_fsh = nullptr;
    DkRasterizerState bound_rasterizer_state{};
    DkColorState bound_color_state{};
    DkColorWriteState bound_color_write_state{};
    DkBlendState bound_blend_state{};
    DkDepthStencilState bound_depth_stencil_state{};
    u32 bound_stencil = ~0u;
    u32 bound_blend_color = ~0u;
    bool bound_state_valid = false;
    // Anything >8 causes funkiness. Don't know why, just does.
    // I don't really care to look into it because this is negligable performance loss.
    static constexpr u32 MaxDrawsPerList = 8;
    u64 list_tick = 0;
    u32 draws_in_list = 0;

    MemoryAllocation null_2d_alloc;
    MemoryAllocation null_cube_alloc;
    DkImage null_2d_image{};
    DkImage null_cube_image{};

    DkRasterizerState rasterizer_state{};
    DkColorState color_state{};
    DkColorWriteState color_write_state{};
    DkBlendState blend_state{};
    DkDepthStencilState depth_stencil_state{};
    DkPrimitive topology = DkPrimitive_Triangles;
    u32 blend_color = 0;
    u8 stencil_reference = 0;
    u8 stencil_compare_mask = 0xFF;
    u8 stencil_write_mask = 0xFF;
};

} // namespace Deko3D
