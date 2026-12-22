// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>
#include "video_core/shader/generator/pica_fs_config.h"
#include "video_core/shader/generator/shader_gen.h"

namespace Pica {
struct ShaderSetup;
}

namespace Deko3D {

/// GLSL or SPIR-V.
using ShaderSource = std::variant<std::string, std::vector<u32>>;

[[nodiscard]] u64 HashSource(const ShaderSource& source);

struct FragmentInput {
    Pica::Shader::FSConfig config;
    u32 depth_from_viewport;
    u32 use_custom_normal;

    [[nodiscard]] u64 Hash() const noexcept {
        return Common::ComputeHash64(this, sizeof(*this));
    }
    [[nodiscard]] std::span<const u8> Bytes() const noexcept {
        return {reinterpret_cast<const u8*>(this), sizeof(*this)};
    }
    static std::optional<FragmentInput> FromBytes(std::span<const u8> bytes);
};
static_assert(std::has_unique_object_representations_v<FragmentInput>);

class FragmentShaderKey {
public:
    explicit FragmentShaderKey(const FragmentInput& input);

    [[nodiscard]] u64 Hash() const noexcept {
        return input.Hash();
    }
    [[nodiscard]] ShaderSource Generate(bool prefer_spirv) const;

private:
    FragmentInput input;
};

[[nodiscard]] std::vector<u8> SerializeVertexInput(
    const Pica::ShaderSetup& setup, const Pica::Shader::Generator::PicaVSConfig& config,
    bool accurate_mul);

[[nodiscard]] std::optional<ShaderSource> GenerateVertexSource(
    const Pica::ShaderSetup& setup, const Pica::Shader::Generator::PicaVSConfig& config,
    bool accurate_mul);
[[nodiscard]] std::optional<ShaderSource> GenerateVertexSource(std::span<const u8> input);

constexpr u64 ShaderInputLayout = Common::HashCombine(
    1, Pica::Shader::FSConfig::StructHash(), sizeof(FragmentInput),
    Pica::Shader::Generator::PicaVSConfigState::StructHash());

} // namespace Deko3D
