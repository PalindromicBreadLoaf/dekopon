// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "citra_switch/banner/banner_draw.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr float CameraHeight = 1.0f;
constexpr float CameraDistance = 44.786f;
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

enum MaterialFlags : std::uint32_t {
    FragmentLighting = 1,
    VertexLighting = 2,
    HemisphereLighting = 4,
    HemisphereOcclusion = 8,
};

enum FragmentFlags : std::uint32_t {
    ClampHighlight = 1,
    UseDistribution0 = 2,
    UseDistribution1 = 4,
    UseGeometricFactor0 = 8,
    UseGeometricFactor1 = 16,
    UseReflection = 32,
};

std::vector<const Light*> LightsOf(const Scene& scene, const Material& material, Light::Type type) {
    std::vector<const Light*> out;
    const auto set = std::ranges::find(scene.light_sets, material.light_set, &LightSet::index);
    if (set == scene.light_sets.end()) {
        return out;
    }
    for (const std::string& name : set->lights) {
        const auto light = std::ranges::find(scene.lights, name, &Light::name);
        if (light != scene.lights.end() && light->type == type) {
            out.push_back(&*light);
        }
    }
    return out;
}

Vec4 LightPosition(const Light& light, const Pose& pose) {
    if (!light.point) {
        return {-light.direction[0], -light.direction[1], -light.direction[2], 0};
    }
    const Matrix to_view = Multiply(ViewMatrix(), pose.spin);
    Vec4 out{0, 0, 0, 1};
    for (std::size_t row = 0; row < 3; ++row) {
        const float* const m = &to_view.m[row * 4];
        out[row] =
            m[0] * light.position[0] + m[1] * light.position[1] + m[2] * light.position[2] + m[3];
    }
    return out;
}

Vec4 Modulate(const Vec4& a, const Vec4& b) {
    return {a[0] * b[0], a[1] * b[1], a[2] * b[2], a[3] * b[3]};
}

std::uint32_t ReachableLuts(std::uint32_t layer) {
    static constexpr std::uint32_t R = 1 << LutRefR;
    static constexpr std::uint32_t GB = 1 << LutRefG | 1 << LutRefB;
    static constexpr std::uint32_t D0 = 1 << LutDist0;
    static constexpr std::uint32_t D1 = 1 << LutDist1;
    static constexpr std::uint32_t F = 1 << LutFresnel;
    static constexpr std::array<std::uint32_t, 8> layers{
        D0 | R,           F | R,           D0 | D1 | R,     D0 | D1 | F,
        D0 | D1 | R | GB, D0 | F | R | GB, D0 | D1 | F | R, D0 | D1 | F | R | GB};
    return layers[std::min<std::uint32_t>(layer, 7)];
}

} // namespace

Matrix ViewMatrix() {
    Matrix view;
    view.m[7] = -CameraHeight;
    view.m[11] = -CameraDistance;
    return view;
}

void FillDrawUniforms(const Scene& scene, const Pose& pose, const Material& material,
                      const Shape& shape, const SubMesh& sub_mesh, float aspect,
                      DrawUniforms& out) {
    out = {};
    const float focal = 1.0f / std::tan(CameraFovY / 2);
    // Depth maps to 0..1.
    out.projection = {focal / aspect, focal, -FarPlane / (FarPlane - NearPlane),
                      -FarPlane * NearPlane / (FarPlane - NearPlane)};

    const Matrix view = ViewMatrix();
    for (std::size_t i = 0; i < MaxBonesPerSubMesh; ++i) {
        Matrix world = pose.root;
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

    out.ambient = material.colors[static_cast<std::size_t>(MapColor::Ambient)];
    out.diffuse = material.colors[static_cast<std::size_t>(MapColor::Diffuse)];
    out.color[0] = shape.has_color ? 1 : 0;
    if ((material.flags & HemisphereLighting) != 0) {
        const auto lights = LightsOf(scene, material, Light::Type::Hemisphere);
        if (!lights.empty()) {
            const Light& light = *lights.front();
            out.color[1] = 1;
            out.color[2] = (material.flags & HemisphereOcclusion) != 0 ? 1 : 0;
            out.hemisphere_ground = light.ambient;
            out.hemisphere_sky = light.diffuse;
            out.hemisphere_direction = {light.direction[0], light.direction[1], light.direction[2],
                                        light.lerp};
        }
    }
    if ((material.flags & VertexLighting) != 0) {
        const auto lights = LightsOf(scene, material, Light::Type::Vertex);
        const std::size_t count = std::min(lights.size(), MaxVertexLights);
        out.color[3] = static_cast<std::int32_t>(count);
        for (std::size_t i = 0; i < count; ++i) {
            out.vertex_lights[i * 3] = LightPosition(*lights[i], pose);
            out.vertex_lights[i * 3 + 1] = Modulate(out.ambient, lights[i]->ambient);
            out.vertex_lights[i * 3 + 2] = Modulate(out.diffuse, lights[i]->diffuse);
        }
    }
}

void FillMaterialUniforms(const Scene& scene, const Pose& pose, const Material& material,
                          MaterialUniforms& out) {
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

    const auto lights = LightsOf(scene, material, Light::Type::Fragment);
    const bool lit = (material.flags & FragmentLighting) != 0 && !lights.empty();
    const bool blends = material.blend_mode == 1 || material.blend_mode == 2;
    out.misc = {static_cast<std::int32_t>(material.buffer_update),
                static_cast<std::int32_t>(material.alpha_test), wrap,
                (lit ? 1 : 0) | ((material.fragment_flags & ClampHighlight) != 0 ? 2 : 0) |
                    (blends ? 0 : 4) | (IsMultiplicative(material) ? 32 : 0) |
                    ((material.fragment_flags & UseGeometricFactor0) != 0 ? 8 : 0) |
                    ((material.fragment_flags & UseGeometricFactor1) != 0 ? 16 : 0)};

    static constexpr std::array<std::int32_t, 6> unit2_coord{2, 1, 1, 1, 2, 2};
    std::int32_t stage_count = 6;
    while (stage_count > 0 && IsPassthrough(material.stages[stage_count - 1])) {
        --stage_count;
    }
    out.coords = {0, 1, unit2_coord[std::min<std::uint32_t>(material.tex_coord_config, 5)],
                  stage_count};

    const bool reflects = (material.fragment_flags & UseReflection) != 0;
    const std::size_t count = std::min(lights.size(), MaxFragmentLights);
    for (std::size_t i = 0; i < count; ++i) {
        const Light& light = *lights[i];
        LightUniforms& uniforms = out.lights[i];
        uniforms.position = LightPosition(light, pose);
        uniforms.attenuation = {light.attenuation_scale, light.attenuation_bias,
                                light.attenuation.present ? 1.0f : 0.0f, 0};
        uniforms.ambient = Modulate(color(MapColor::Ambient), light.ambient);
        uniforms.diffuse = Modulate(color(MapColor::Diffuse), light.diffuse);
        uniforms.specular0 = Modulate(color(MapColor::Specular0), light.specular0);
        uniforms.specular1 =
            reflects ? light.specular1 : Modulate(color(MapColor::Specular1), light.specular1);
    }
    out.base_color = color(MapColor::Emission);
    for (const Light* light : LightsOf(scene, material, Light::Type::Ambient)) {
        for (int c = 0; c < 3; ++c) {
            out.base_color[c] += color(MapColor::Ambient)[c] * light->ambient[c];
        }
    }
    out.bump = {static_cast<std::int32_t>(material.bump_mode),
                static_cast<std::int32_t>(material.bump_texture), material.bump_renormalize ? 1 : 0,
                0};

    std::uint32_t wanted = 1 << LutFresnel;
    wanted |= (material.fragment_flags & UseDistribution0) != 0 ? 1 << LutDist0 : 0;
    wanted |= (material.fragment_flags & UseDistribution1) != 0 ? 1 << LutDist1 : 0;
    wanted |= reflects ? 1 << LutRefR | 1 << LutRefG | 1 << LutRefB : 0;
    wanted &= ReachableLuts(material.light_layer);
    std::int32_t mask = 0;
    for (std::size_t i = 0; i < NumLuts; ++i) {
        const Lut& lut = material.luts[i];
        mask |= lut.present ? static_cast<std::int32_t>(wanted & (1u << i)) : 0;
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

void FillLutUniforms(const Scene& scene, const Material& material, LutUniforms& out) {
    for (std::size_t i = 0; i < NumLuts; ++i) {
        std::copy(material.luts[i].table.begin(), material.luts[i].table.end(),
                  out.values.begin() + i * 256);
    }
    const auto lights = LightsOf(scene, material, Light::Type::Fragment);
    for (std::size_t i = 0; i < std::min(lights.size(), MaxFragmentLights); ++i) {
        std::ranges::copy(lights[i]->attenuation.table, out.values.begin() + (NumLuts + i) * 256);
    }
}

bool IsAdditive(const Material& material) {
    const std::uint32_t destination = (material.blend_config >> 20) & 0xF;
    return (material.blend_mode == 1 || material.blend_mode == 2) && destination == 1;
}

bool IsMultiplicative(const Material& material) {
    constexpr std::uint32_t DestinationColor = 4;
    return (material.blend_mode == 1 || material.blend_mode == 2) &&
           ((material.blend_config >> 16) & 0xFF) == DestinationColor;
}

} // namespace SwitchFrontend::Banner
