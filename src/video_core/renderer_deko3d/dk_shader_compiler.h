// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <string_view>
#include <vector>
#include "common/common_types.h"
#include "video_core/renderer_deko3d/dk_shader_source.h"

namespace Deko3D::ShaderCompiler {

enum class Stage {
    Vertex,
    Geometry,
    Fragment,
    Compute,
};

/// Bump whenever the compiler output changes.
constexpr u32 CompilerRevision = 1;

// Runs GLSL through libuamrt and returns the resulting DKSH.
[[nodiscard]] std::optional<std::vector<u8>> CompileShader(Stage stage, std::string_view source,
                                                           std::string_view name);
[[nodiscard]] std::optional<std::vector<u8>> CompileSource(Stage stage, const ShaderSource& source,
                                                           std::string_view name);

} // namespace Deko3D::ShaderCompiler
