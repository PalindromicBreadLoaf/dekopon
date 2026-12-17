// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>

#include "citra_switch/banner/banner_scene.h"

namespace SwitchFrontend::Banner {

// std140 mirrors of the uniform blocks in the banner shaders.
struct DrawUniforms {
    Vec4 projection;
    std::array<Vec4, MaxBonesPerSubMesh * 3> bones;
    std::array<Vec4, 6> uv_rows;
    std::array<std::int32_t, 4> uv_source;
    std::array<std::int32_t, 4> uv_mapping;
    std::array<std::int32_t, 4> skin;
};

struct LightUniforms {
    Vec4 direction;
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
    Vec4 diffuse;
    Vec4 specular0;
    Vec4 specular1;
    std::array<LightUniforms, 3> lights;
    std::array<std::int32_t, 4> lighting;
    std::array<std::array<std::int32_t, 4>, 6> lut_info;
    std::array<Vec4, 2> lut_scale;
};

struct LutUniforms {
    std::array<float, NumLuts * 256> values;
};

Matrix ViewMatrix();

void FillDrawUniforms(const Scene& scene, const Pose& pose, const Material& material,
                      const SubMesh& sub_mesh, float aspect, DrawUniforms& out);
void FillMaterialUniforms(const Scene& scene, const Material& material, MaterialUniforms& out);
void FillLutUniforms(const Material& material, LutUniforms& out);

bool IsAdditive(const Material& material);

} // namespace SwitchFrontend::Banner
