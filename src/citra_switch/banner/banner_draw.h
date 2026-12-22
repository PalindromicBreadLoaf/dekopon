// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>

#include "citra_switch/banner/banner_scene.h"

namespace SwitchFrontend::Banner {

constexpr std::size_t MaxFragmentLights = 4;
constexpr std::size_t MaxVertexLights = 2;

// std140 mirrors of the uniform blocks in the banner shaders.
struct DrawUniforms {
    Vec4 projection;
    std::array<Vec4, MaxBonesPerSubMesh * 3> bones;
    std::array<Vec4, 6> uv_rows;
    std::array<std::int32_t, 4> uv_source;
    std::array<std::int32_t, 4> uv_mapping;
    std::array<std::int32_t, 4> skin;
    Vec4 ambient;
    Vec4 diffuse;
    std::array<std::int32_t, 4> color; // vertex colour, hemisphere, occlusion, vertex lights
    Vec4 hemisphere_ground;
    Vec4 hemisphere_sky;
    Vec4 hemisphere_direction;
    std::array<Vec4, MaxVertexLights * 3> vertex_lights; // position, ambient, diffuse
};

struct LightUniforms {
    Vec4 position; // w is 0 for a directional light
    Vec4 attenuation;
    Vec4 ambient;
    Vec4 diffuse;
    Vec4 specular0;
    Vec4 specular1;
};

struct MaterialUniforms {
    std::array<std::array<std::int32_t, 4>, 6> stages;
    std::array<Vec4, 6> constants;
    Vec4 buffer_color;
    std::array<std::int32_t, 4> misc;
    std::array<std::int32_t, 4> coords;
    std::array<Vec4, 3> borders;
    Vec4 base_color;
    std::array<std::int32_t, 4> bump;
    std::array<LightUniforms, MaxFragmentLights> lights;
    std::array<std::int32_t, 4> lighting;
    std::array<std::array<std::int32_t, 4>, 6> lut_info;
    std::array<Vec4, 2> lut_scale;
};

struct LutUniforms {
    std::array<float, (NumLuts + MaxFragmentLights) * 256> values;
};

Matrix ViewMatrix();

void FillDrawUniforms(const Scene& scene, const Pose& pose, const Material& material,
                      const Shape& shape, const SubMesh& sub_mesh, float aspect, DrawUniforms& out);
void FillMaterialUniforms(const Scene& scene, const Pose& pose, const Material& material,
                          MaterialUniforms& out);
void FillLutUniforms(const Scene& scene, const Material& material, LutUniforms& out);

bool IsAdditive(const Material& material);
/// Multiplies what is behind it by its colour.
bool IsMultiplicative(const Material& material);

} // namespace SwitchFrontend::Banner
