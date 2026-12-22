// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>

#include <borealis.hpp>
#include <borealis/platforms/switch/switch_video.hpp>
#include <nanovg/framework/CCmdMemRing.h>
#include <nanovg/framework/CMemPool.h>
#include <nanovg/framework/CShader.h>

#include "citra_switch/banner/banner_draw.h"
#include "citra_switch/banner/banner_renderer.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr std::uint32_t TargetWidth = 480;
constexpr std::uint32_t TargetHeight = 288;
constexpr std::uint32_t TargetDescriptor = 3000;
constexpr std::uint32_t TextureDescriptors = TargetDescriptor + 1;
constexpr std::uint32_t MaxTextures = 256;
constexpr std::uint32_t CommandSliceSize = 0x100000;
constexpr std::uint32_t SamplerNearest = 2;
constexpr std::uint32_t SamplerRepeatX = 4;
constexpr std::uint32_t SamplerRepeatY = 8;

constexpr std::uint32_t Align(std::size_t size, std::size_t alignment) {
    return static_cast<std::uint32_t>((size + alignment - 1) / alignment * alignment);
}

constexpr std::uint32_t DrawSize = Align(sizeof(DrawUniforms), DK_UNIFORM_BUF_ALIGNMENT);
constexpr std::uint32_t MaterialSize = Align(sizeof(MaterialUniforms), DK_UNIFORM_BUF_ALIGNMENT);
constexpr std::uint32_t LutSize = Align(sizeof(LutUniforms), DK_UNIFORM_BUF_ALIGNMENT);
constexpr std::uint32_t BlitSize = DK_UNIFORM_BUF_ALIGNMENT;

DkBlendFactor BlendFactor(std::uint32_t factor) {
    static constexpr std::array<DkBlendFactor, 15> factors{
        DkBlendFactor_Zero,        DkBlendFactor_One,           DkBlendFactor_SrcColor,
        DkBlendFactor_InvSrcColor, DkBlendFactor_DstColor,      DkBlendFactor_InvDstColor,
        DkBlendFactor_SrcAlpha,    DkBlendFactor_InvSrcAlpha,   DkBlendFactor_DstAlpha,
        DkBlendFactor_InvDstAlpha, DkBlendFactor_ConstColor,    DkBlendFactor_InvConstColor,
        DkBlendFactor_ConstAlpha,  DkBlendFactor_InvConstAlpha, DkBlendFactor_SrcAlphaSaturate};
    return factor < factors.size() ? factors[factor] : DkBlendFactor_One;
}

DkBlendOp BlendOp(std::uint32_t equation) {
    static constexpr std::array<DkBlendOp, 5> ops{DkBlendOp_Add, DkBlendOp_Sub, DkBlendOp_RevSub,
                                                  DkBlendOp_Min, DkBlendOp_Max};
    return equation < ops.size() ? ops[equation] : DkBlendOp_Add;
}

DkCompareOp CompareOp(std::uint32_t function) {
    static constexpr std::array<DkCompareOp, 8> ops{
        DkCompareOp_Never, DkCompareOp_Always, DkCompareOp_Equal,   DkCompareOp_NotEqual,
        DkCompareOp_Less,  DkCompareOp_Lequal, DkCompareOp_Greater, DkCompareOp_Gequal};
    return ops[function & 7];
}

DkFace CullFace(std::uint32_t culling) {
    switch (culling) {
    case 0:
        return DkFace_Front;
    case 1:
        return DkFace_Back;
    case 2:
        return DkFace_FrontAndBack;
    default:
        return DkFace_None;
    }
}

struct MeshBuffer {
    CMemPool::Handle vertices;
    CMemPool::Handle indices;
};

struct Layer {
    const Scene* scene{};
    Pose pose;
    std::vector<MeshBuffer> shapes;
    std::uint32_t first_texture{};
};

} // namespace

struct Renderer::Impl {
    brls::SwitchVideoContext* video;
    dk::Device device;
    dk::Queue queue;

    CMemPool code_pool;
    CMemPool data_pool;
    CMemPool image_pool;

    CShader banner_vertex;
    CShader banner_fragment;
    CShader blit_vertex;
    CShader blit_fragment;

    dk::UniqueCmdBuf cmdbuf;
    CCmdMemRing<2> render_commands;
    CCmdMemRing<2> blit_commands;
    CMemPool::Handle uniforms;

    dk::Image color;
    dk::Image depth;
    CMemPool::Handle color_memory;
    CMemPool::Handle depth_memory;

    std::shared_ptr<const std::vector<Scene>> scenes;
    std::vector<Layer> layers;
    std::vector<CMemPool::Handle> staging;
    std::vector<dk::Image> textures;
    std::vector<CMemPool::Handle> texture_memory;

    explicit Impl(brls::SwitchVideoContext* video_)
        : video{video_}, device{video->getDeko3dDevice()}, queue{video->getQueue()},
          code_pool{device,
                    DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code,
                    0x20000},
          data_pool{device, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached, 0x400000},
          image_pool{device, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image, 0x800000} {}

    ~Impl() {
        queue.waitIdle();
        ReleaseScenes();
        uniforms.destroy();
        color_memory.destroy();
        depth_memory.destroy();
    }

    bool Initialize() {
        if (!banner_vertex.load(code_pool, "romfs:/shaders/banner_vsh.dksh") ||
            !banner_fragment.load(code_pool, "romfs:/shaders/banner_fsh.dksh") ||
            !blit_vertex.load(code_pool, "romfs:/shaders/banner_blit_vsh.dksh") ||
            !blit_fragment.load(code_pool, "romfs:/shaders/banner_blit_fsh.dksh")) {
            return false;
        }
        cmdbuf = dk::CmdBufMaker{device}.create();
        uniforms = data_pool.allocate(DrawSize + MaterialSize + LutSize + BlitSize,
                                      DK_UNIFORM_BUF_ALIGNMENT);
        if (!uniforms || !render_commands.allocate(data_pool, CommandSliceSize) ||
            !blit_commands.allocate(data_pool, 0x1000)) {
            return false;
        }
        return CreateTargets();
    }

    bool CreateTarget(dk::Image& image, CMemPool::Handle& memory, DkImageFormat format,
                      std::uint32_t flags) {
        dk::ImageLayout layout;
        dk::ImageLayoutMaker{device}
            .setFlags(flags)
            .setFormat(format)
            .setDimensions(TargetWidth, TargetHeight)
            .initialize(layout);
        memory = image_pool.allocate(layout.getSize(), layout.getAlignment());
        if (!memory) {
            return false;
        }
        image.initialize(layout, memory.getMemBlock(), memory.getOffset());
        return true;
    }

    bool CreateTargets() {
        return CreateTarget(color, color_memory, DkImageFormat_RGBA8_Unorm,
                            DkImageFlags_UsageRender | DkImageFlags_HwCompression) &&
               CreateTarget(depth, depth_memory, DkImageFormat_ZF32,
                            DkImageFlags_UsageRender | DkImageFlags_HwCompression);
    }

    void ReleaseScenes() {
        for (Layer& layer : layers) {
            for (MeshBuffer& shape : layer.shapes) {
                shape.vertices.destroy();
                shape.indices.destroy();
            }
        }
        for (CMemPool::Handle& memory : texture_memory) {
            memory.destroy();
        }
        for (CMemPool::Handle& memory : staging) {
            memory.destroy();
        }
        staging.clear();
        scenes.reset();
        layers.clear();
        textures.clear();
        texture_memory.clear();
    }

    template <typename T>
    CMemPool::Handle Upload(const std::vector<T>& data, std::uint32_t alignment) {
        const std::size_t size = data.size() * sizeof(T);
        CMemPool::Handle memory = data_pool.allocate(
            static_cast<std::uint32_t>(std::max<std::size_t>(size, 4)), alignment);
        if (memory) {
            std::memcpy(memory.getCpuAddr(), data.data(), size);
        }
        return memory;
    }

    bool UploadTexture(const Texture& texture) {
        if (textures.size() >= MaxTextures) {
            return false;
        }
        dk::ImageLayout layout;
        dk::ImageLayoutMaker{device}
            .setFormat(DkImageFormat_RGBA8_Unorm)
            .setDimensions(texture.width, texture.height)
            .initialize(layout);
        CMemPool::Handle memory = image_pool.allocate(layout.getSize(), layout.getAlignment());
        CMemPool::Handle source = Upload(texture.rgba, DK_IMAGE_LINEAR_STRIDE_ALIGNMENT);
        if (!memory || !source) {
            memory.destroy();
            source.destroy();
            return false;
        }
        const std::uint32_t index = static_cast<std::uint32_t>(textures.size());
        texture_memory.push_back(memory);
        staging.push_back(source);
        textures.emplace_back();
        textures.back().initialize(layout, memory.getMemBlock(), memory.getOffset());

        dk::ImageView view{textures.back()};
        cmdbuf.copyBufferToImage({source.getGpuAddr()}, view,
                                 {0, 0, 0, texture.width, texture.height, 1});
        dk::ImageDescriptor descriptor;
        descriptor.initialize(view);
        video->getImageDescriptor()->update(cmdbuf, TextureDescriptors + index, descriptor);
        return true;
    }

    void SetScenes(std::shared_ptr<const std::vector<Scene>> new_scenes) {
        queue.waitIdle();
        ReleaseScenes();
        scenes = std::move(new_scenes);

        render_commands.begin(cmdbuf);
        bool complete = true;
        for (const Scene& scene : *scenes) {
            Layer layer;
            layer.scene = &scene;
            layer.first_texture = static_cast<std::uint32_t>(textures.size());
            for (const Texture& texture : scene.textures) {
                complete = complete && UploadTexture(texture);
            }
            for (const Shape& shape : scene.shapes) {
                MeshBuffer buffer{Upload(shape.vertices, alignof(Vertex)),
                                  Upload(shape.indices, 4)};
                complete = complete && buffer.vertices && buffer.indices;
                layer.shapes.push_back(buffer);
            }
            layers.push_back(std::move(layer));
        }
        cmdbuf.barrier(DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);
        queue.submitCommands(render_commands.end(cmdbuf));
        if (!complete) {
            brls::Logger::warning("banner: out of memory");
            queue.waitIdle();
            ReleaseScenes();
        }
    }

    template <typename T>
    void Push(std::uint32_t offset, std::uint32_t capacity, const T& data) {
        cmdbuf.pushConstants(uniforms.getGpuAddr() + offset, capacity, 0, sizeof(T), &data);
    }

    void BindPipeline() {
        cmdbuf.bindShaders(DkStageFlag_GraphicsMask, {banner_vertex, banner_fragment});

        std::array<DkVtxAttribState, 9> attributes{};
        const auto attribute = [](std::size_t offset, DkVtxAttribSize size) {
            DkVtxAttribState state{};
            state.offset = static_cast<std::uint32_t>(offset);
            state.size = size;
            state.type = DkVtxAttribType_Float;
            return state;
        };
        attributes[0] = attribute(offsetof(Vertex, position), DkVtxAttribSize_3x32);
        attributes[1] = attribute(offsetof(Vertex, normal), DkVtxAttribSize_3x32);
        attributes[2] = attribute(offsetof(Vertex, color), DkVtxAttribSize_4x32);
        for (std::size_t i = 0; i < 3; ++i) {
            attributes[3 + i] =
                attribute(offsetof(Vertex, uv) + i * sizeof(Vec2), DkVtxAttribSize_2x32);
        }
        attributes[6] = attribute(offsetof(Vertex, bones), DkVtxAttribSize_4x32);
        attributes[7] = attribute(offsetof(Vertex, weights), DkVtxAttribSize_4x32);
        attributes[8] = attribute(offsetof(Vertex, tangent), DkVtxAttribSize_3x32);
        cmdbuf.bindVtxAttribState(attributes);
        cmdbuf.bindVtxBufferState({{sizeof(Vertex), 0}});

        const DkGpuAddr base = uniforms.getGpuAddr();
        cmdbuf.bindUniformBuffer(DkStage_Vertex, 0, base, DrawSize);
        cmdbuf.bindUniformBuffer(DkStage_Fragment, 1, base + DrawSize, MaterialSize);
        cmdbuf.bindUniformBuffer(DkStage_Fragment, 2, base + DrawSize + MaterialSize, LutSize);
    }

    void BindMaterial(const Layer& layer, const Material& material) {
        dk::RasterizerState rasterizer;
        rasterizer.setCullMode(CullFace(material.culling));
        rasterizer.setFrontFace(DkFrontFace_CCW);
        cmdbuf.bindRasterizerState(rasterizer);

        dk::DepthStencilState depth_state;
        depth_state.setDepthTestEnable(material.depth_test);
        depth_state.setDepthWriteEnable(material.depth_test && material.depth_write);
        depth_state.setDepthCompareOp(CompareOp(material.depth_func));
        cmdbuf.bindDepthStencilState(depth_state);

        const bool blends = material.blend_mode == 1 || material.blend_mode == 2;
        cmdbuf.bindColorState(dk::ColorState{}.setBlendEnable(0, blends));
        if (blends) {
            const std::uint32_t config = material.blend_config;
            const bool additive = IsAdditive(material);
            dk::BlendState blend;
            blend.setOps(BlendOp(config & 7), DkBlendOp_Add);
            blend.setFactors(BlendFactor((config >> 16) & 0xF), BlendFactor((config >> 20) & 0xF),
                             additive ? DkBlendFactor_Zero : DkBlendFactor_One,
                             additive ? DkBlendFactor_One : DkBlendFactor_InvSrcAlpha);
            cmdbuf.bindBlendStates(0, {blend});
            cmdbuf.setBlendConst(material.blend_color[0], material.blend_color[1],
                                 material.blend_color[2], material.blend_color[3]);
        }

        for (std::uint32_t unit = 0; unit < 3; ++unit) {
            const TexMapper& mapper = material.mappers[unit];
            if (mapper.texture < 0) {
                continue;
            }
            const std::uint32_t sampler = (mapper.linear ? 0 : SamplerNearest) |
                                          (mapper.wrap_u == 2 ? SamplerRepeatX : 0) |
                                          (mapper.wrap_v == 2 ? SamplerRepeatY : 0);
            cmdbuf.bindTextures(
                DkStage_Fragment, unit,
                dkMakeTextureHandle(TextureDescriptors + layer.first_texture + mapper.texture,
                                    sampler));
        }
    }

    void Render(float frame, float spin) {
        render_commands.begin(cmdbuf);

        dk::ImageView color_view{color};
        dk::ImageView depth_view{depth};
        cmdbuf.bindRenderTargets(&color_view, &depth_view);
        cmdbuf.setViewports(0, {{0.0f, 0.0f, TargetWidth, TargetHeight, 0.0f, 1.0f}});
        cmdbuf.setScissors(0, {{0, 0, TargetWidth, TargetHeight}});
        cmdbuf.bindColorWriteState(dk::ColorWriteState{});
        cmdbuf.clearColor(0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 0.0f);
        cmdbuf.clearDepthStencil(true, 1.0f, 0, 0);
        cmdbuf.barrier(DkBarrier_None, DkInvalidateFlags_Image | DkInvalidateFlags_Shader);
        BindPipeline();

        const float aspect = static_cast<float>(TargetWidth) / TargetHeight;
        const Matrix view = ViewMatrix();
        for (Layer& layer : layers) {
            Evaluate(*layer.scene, frame, spin, view, layer.pose);
            for (const std::uint32_t index : layer.pose.draw_order) {
                const Mesh& mesh = layer.scene->meshes[index];
                const Shape& shape = layer.scene->shapes[mesh.shape];
                const Material& material = layer.pose.materials[mesh.material];
                BindMaterial(layer, material);

                MaterialUniforms material_uniforms;
                FillMaterialUniforms(*layer.scene, layer.pose, material, material_uniforms);
                Push(DrawSize, MaterialSize, material_uniforms);
                const bool attenuated =
                    std::ranges::any_of(material_uniforms.lights, [](const LightUniforms& light) {
                        return light.attenuation[2] != 0;
                    });
                if (material_uniforms.lighting[2] != 0 || attenuated) {
                    LutUniforms luts{};
                    FillLutUniforms(*layer.scene, material, luts);
                    Push(DrawSize + MaterialSize, LutSize, luts);
                }

                const MeshBuffer& buffer = layer.shapes[mesh.shape];
                cmdbuf.bindVtxBuffer(0, buffer.vertices.getGpuAddr(), buffer.vertices.getSize());
                cmdbuf.bindIdxBuffer(DkIdxFormat_Uint16, buffer.indices.getGpuAddr());
                for (const SubMesh& sub_mesh : shape.sub_meshes) {
                    DrawUniforms draw;
                    FillDrawUniforms(*layer.scene, layer.pose, material, shape, sub_mesh, aspect,
                                     draw);
                    Push(0, DrawSize, draw);
                    cmdbuf.drawIndexed(DkPrimitive_Triangles, sub_mesh.index_count, 1,
                                       sub_mesh.first_index, 0, 0);
                }
            }
        }

        cmdbuf.barrier(DkBarrier_Full, DkInvalidateFlags_Image);
        queue.submitCommands(render_commands.end(cmdbuf));
    }

    void Composite(float x, float y, float width, float height) {
        blit_commands.begin(cmdbuf);

        dk::ImageDescriptor descriptor;
        descriptor.initialize(dk::ImageView{color});
        video->getImageDescriptor()->update(cmdbuf, TargetDescriptor, descriptor);
        cmdbuf.barrier(DkBarrier_None, DkInvalidateFlags_Descriptors);

        cmdbuf.setViewports(0, {{x, y, width, height, 0.0f, 1.0f}});
        cmdbuf.bindShaders(DkStageFlag_GraphicsMask, {blit_vertex, blit_fragment});
        cmdbuf.bindRasterizerState(dk::RasterizerState{}.setCullMode(DkFace_None));
        cmdbuf.bindDepthStencilState(
            dk::DepthStencilState{}.setDepthTestEnable(false).setDepthWriteEnable(false));
        cmdbuf.bindColorState(dk::ColorState{}.setBlendEnable(0, true));
        cmdbuf.bindColorWriteState(dk::ColorWriteState{});
        // The offscreen image is already premultiplied.
        dk::BlendState blend;
        blend.setFactors(DkBlendFactor_One, DkBlendFactor_InvSrcAlpha, DkBlendFactor_One,
                         DkBlendFactor_InvSrcAlpha);
        cmdbuf.bindBlendStates(0, {blend});
        cmdbuf.bindVtxAttribState({});
        cmdbuf.bindTextures(DkStage_Fragment, 0, dkMakeTextureHandle(TargetDescriptor, 0));
        cmdbuf.draw(DkPrimitive_TriangleStrip, 4, 1, 0, 0);

        const auto screen_width = static_cast<std::uint32_t>(brls::Application::windowWidth);
        const auto screen_height = static_cast<std::uint32_t>(brls::Application::windowHeight);
        cmdbuf.setViewports(0, {{0.0f, 0.0f, static_cast<float>(screen_width),
                                 static_cast<float>(screen_height), 0.0f, 1.0f}});
        queue.submitCommands(blit_commands.end(cmdbuf));
    }
};

Renderer::Renderer() = default;
Renderer::~Renderer() = default;

std::unique_ptr<Renderer> Renderer::Create() {
    auto* video =
        static_cast<brls::SwitchVideoContext*>(brls::Application::getPlatform()->getVideoContext());
    std::unique_ptr<Renderer> renderer{new Renderer};
    renderer->impl = std::make_unique<Impl>(video);
    if (!renderer->impl->Initialize()) {
        brls::Logger::error("banner: renderer unavailable");
        return nullptr;
    }
    return renderer;
}

void Renderer::SetScenes(std::shared_ptr<const std::vector<Scene>> scenes) {
    impl->SetScenes(std::move(scenes));
}

bool Renderer::HasScenes() const {
    return !impl->layers.empty();
}

void Renderer::Render(float frame, float spin) {
    impl->Render(frame, spin);
}

void Renderer::Composite(float x, float y, float width, float height) {
    impl->Composite(x, y, width, height);
}

} // namespace SwitchFrontend::Banner
