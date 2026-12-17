// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>

#include "citra_switch/banner/banner_draw.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr float CameraHeight = 0.0f;
constexpr float CameraDistance = 44.8f;
constexpr float CameraFovY = 0.5236f;
constexpr float NearPlane = 1.0f;
constexpr float FarPlane = 1000.0f;

// Whether a combiner stage only hands on the previous one's result.
bool IsPassthrough(const TevStage& stage) {
    return (stage.sources & 0x000F000F) == 0x000F000F && (stage.operands & 0x700F) == 0 &&
           stage.combine == 0 && stage.scale == 0;
}

// Rows of the 2x3 matrix a texture coordinate's scale, rotation, and translation produce.
void UvTransform(const TexCoord& coord, Vec4& u, Vec4& v) {
    const float sx = coord.scale[0];
    const float sy = coord.scale[1];
    const float tx = coord.translation[0];
    const float ty = coord.translation[1];
    const float c = std::cos(coord.rotation);
    const float s = std::sin(coord.rotation);

    float offset_u = 0;
    float offset_v = 0;
    switch (coord.transform) {
    case 0: // Maya
        offset_u = sx * ((0.5f * s - 0.5f * c) + 0.5f - tx);
        offset_v = sy * ((-0.5f * s - 0.5f * c) + 0.5f - ty);
        break;
    case 1: // Softimage
        offset_u = sx * (-c * tx - s * ty);
        offset_v = sy * (s * tx - c * ty);
        break;
    default: // 3ds Max
        offset_u = sx * c * (-tx - 0.5f) - sx * s * (ty - 0.5f) + 0.5f;
        offset_v = sy * s * (-tx - 0.5f) + sy * c * (ty - 0.5f) + 0.5f;
        break;
    }
    u = {sx * c, -sx * s, offset_u, 0};
    v = {sy * s, sy * c, offset_v, 0};
}

} // namespace

Matrix ViewMatrix() {
    Matrix view;
    view.m[7] = -CameraHeight;
    view.m[11] = -CameraDistance;
    return view;
}

void FillDrawUniforms(const Scene& scene, const Pose& pose, const Material& material,
                      const SubMesh& sub_mesh, float aspect, DrawUniforms& out) {
    const float focal = 1.0f / std::tan(CameraFovY / 2);
    // Depth maps to 0..1.
    out.projection = {focal / aspect, focal, -FarPlane / (FarPlane - NearPlane),
                      -FarPlane * NearPlane / (FarPlane - NearPlane)};

    const Matrix view = Multiply(ViewMatrix(), scene.correction);
    for (std::size_t i = 0; i < MaxBonesPerSubMesh; ++i) {
        Matrix world = scene.model_transform;
        if (i < sub_mesh.bones.size() && sub_mesh.bones[i] < pose.bone_world.size()) {
            const std::uint32_t bone = sub_mesh.bones[i];
            world = pose.bone_world[bone];
            if (sub_mesh.smooth) {
                world = Multiply(world, scene.bones[bone].inverse_bind);
            }
        }
        const Matrix model_view = Multiply(view, world);
        for (std::size_t row = 0; row < 3; ++row) {
            std::copy_n(model_view.m.begin() + row * 4, 4, out.bones[i * 3 + row].begin());
        }
    }

    for (std::size_t i = 0; i < 3; ++i) {
        const TexCoord& coord = material.tex_coords[i];
        UvTransform(coord, out.uv_rows[i * 2], out.uv_rows[i * 2 + 1]);
        out.uv_source[i] = static_cast<std::int32_t>(coord.source);
        out.uv_mapping[i] = static_cast<std::int32_t>(coord.mapping);
    }
    out.skin = {sub_mesh.smooth ? 1 : 0, 0, 0, 0};
}

void FillMaterialUniforms(const Scene& scene, const Material& material, MaterialUniforms& out) {
    out = {};
    const auto color = [&](MapColor which) {
        return material.colors[static_cast<std::size_t>(which)];
    };

    for (std::size_t i = 0; i < 6; ++i) {
        const TevStage& stage = material.stages[i];
        out.stages[i] = {
            static_cast<std::int32_t>(stage.sources), static_cast<std::int32_t>(stage.operands),
            static_cast<std::int32_t>(stage.combine), static_cast<std::int32_t>(stage.scale)};
        // Constant0..5, then emission, ambient, diffuse, speculars.
        static constexpr std::array<MapColor, 11> constants{
            MapColor::Constant0,
            static_cast<MapColor>(static_cast<int>(MapColor::Constant0) + 1),
            static_cast<MapColor>(static_cast<int>(MapColor::Constant0) + 2),
            static_cast<MapColor>(static_cast<int>(MapColor::Constant0) + 3),
            static_cast<MapColor>(static_cast<int>(MapColor::Constant0) + 4),
            MapColor::Constant5,
            MapColor::Emission,
            MapColor::Ambient,
            MapColor::Diffuse,
            MapColor::Specular0,
            MapColor::Specular1};
        out.constants[i] = color(constants[std::min<std::uint32_t>(stage.constant, 10)]);
    }
    out.buffer_color = material.buffer_color;

    std::int32_t wrap = 0;
    for (int i = 0; i < 3; ++i) {
        const TexMapper& mapper = material.mappers[i];
        wrap |= static_cast<std::int32_t>((mapper.wrap_u & 3) | (mapper.wrap_v & 3) << 2)
                << (i * 4);
        out.borders[i] = mapper.border;
    }

    const bool lit = (material.flags & 1) != 0;
    const bool vertex_lit = !lit && (material.flags & 2) != 0;
    const bool blends = material.blend_mode == 1 || material.blend_mode == 2;
    out.misc = {static_cast<std::int32_t>(material.buffer_update),
                static_cast<std::int32_t>(material.alpha_test), wrap,
                (lit ? 1 : 0) | (vertex_lit ? 2 : 0) | (blends ? 0 : 4)};

    static constexpr std::array<std::int32_t, 6> unit2_coord{2, 1, 1, 1, 2, 2};
    std::int32_t stage_count = 6;
    while (stage_count > 0 && IsPassthrough(material.stages[stage_count - 1])) {
        --stage_count;
    }
    out.coords = {0, 1, unit2_coord[std::min<std::uint32_t>(material.tex_coord_config, 5)],
                  stage_count};

    std::array<Light, 3> lights{};
    std::size_t count = std::min(scene.lights.size(), lights.size());
    std::copy_n(scene.lights.begin(), count, lights.begin());
    Vec4 ambient = scene.global_ambient;
    if (count == 0) {
        count = 1;
        lights[0].direction = {-0.3f, -0.4f, -0.87f};
        lights[0].diffuse = {0.8f, 0.8f, 0.8f, 1};
        lights[0].specular0 = {0.5f, 0.5f, 0.5f, 1};
        ambient = {0.3f, 0.3f, 0.3f, 1};
    }
    for (std::size_t i = 0; i < count; ++i) {
        out.lights[i] = {{lights[i].direction[0], lights[i].direction[1], lights[i].direction[2]},
                         lights[i].diffuse,
                         lights[i].specular0,
                         lights[i].specular1};
        for (int c = 0; c < 3; ++c) {
            ambient[c] += lights[i].ambient[c];
        }
    }
    for (int c = 0; c < 3; ++c) {
        out.base_color[c] = color(MapColor::Emission)[c] + color(MapColor::Ambient)[c] * ambient[c];
    }
    out.diffuse = color(MapColor::Diffuse);
    out.specular0 = color(MapColor::Specular0);
    out.specular1 = color(MapColor::Specular1);

    std::int32_t mask = 0;
    for (std::size_t i = 0; i < NumLuts; ++i) {
        const Lut& lut = material.luts[i];
        mask |= (lut.present ? 1 : 0) << i;
        out.lut_info[i] = {static_cast<std::int32_t>(lut.input), lut.absolute ? 1 : 0, 0, 0};
        out.lut_scale[i / 4][i % 4] = lut.scale;
    }
    std::int32_t textures = 0;
    for (int i = 0; i < 3; ++i) {
        textures |= (material.mappers[i].texture >= 0 ? 1 : 0) << i;
    }
    out.lighting = {static_cast<std::int32_t>(count),
                    static_cast<std::int32_t>(material.fresnel_selector), mask, textures};
}

void FillLutUniforms(const Material& material, LutUniforms& out) {
    for (std::size_t i = 0; i < NumLuts; ++i) {
        std::copy(material.luts[i].table.begin(), material.luts[i].table.end(),
                  out.values.begin() + i * 256);
    }
}

bool IsAdditive(const Material& material) {
    const std::uint32_t destination = (material.blend_config >> 20) & 0xF;
    return (material.blend_mode == 1 || material.blend_mode == 2) && destination == 1;
}

} // namespace SwitchFrontend::Banner
