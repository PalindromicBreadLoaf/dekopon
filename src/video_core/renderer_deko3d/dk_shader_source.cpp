// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <type_traits>
#include "video_core/pica/shader_setup.h"
#include "video_core/renderer_deko3d/dk_shader_source.h"
#include "video_core/shader/generator/glsl_fs_shader_gen.h"
#include "video_core/shader/generator/glsl_shader_gen.h"
#include "video_core/shader/generator/spv_fs_shader_gen.h"

namespace Deko3D {

namespace Generator = Pica::Shader::Generator;

namespace {

struct VertexInputHeader {
    Generator::PicaVSConfigState config;
    u32 accurate_mul;
    u32 program_words;
    u32 swizzle_words;
};
static_assert(std::is_trivially_copyable_v<VertexInputHeader>);

Pica::Shader::Profile MakeFragmentProfile(bool depth_from_viewport) {
    return Pica::Shader::Profile{
        .has_separable_shaders = true,
        .has_blend_minmax_factor = true,
        .has_minus_one_to_one_range = false,
        .has_logic_op = true,
        .depth_from_viewport = depth_from_viewport,
        .implicit_tex_lod = true,
        .is_vulkan = false,
    };
}

} // Anonymous namespace

u64 HashSource(const ShaderSource& source) {
    return std::visit(
        [](const auto& code) {
            return Common::ComputeHash64(code.data(), code.size() * sizeof(code[0]));
        },
        source);
}

std::optional<FragmentInput> FragmentInput::FromBytes(std::span<const u8> bytes) {
    std::array<u8, sizeof(FragmentInput)> raw;
    if (bytes.size() != raw.size()) {
        return std::nullopt;
    }
    std::memcpy(raw.data(), bytes.data(), raw.size());
    return std::bit_cast<FragmentInput>(raw);
}

FragmentShaderKey::FragmentShaderKey(const FragmentInput& input_) : input{input_} {
    using Pica::RasterizerRegs;
    input.config.Normalize();
    input.config.Canonicalize(MakeFragmentProfile(input.depth_from_viewport != 0));

    auto& scissor_mode = input.config.framebuffer.scissor_test_mode;
    if (scissor_mode == RasterizerRegs::ScissorMode::Include) {
        scissor_mode.Assign(RasterizerRegs::ScissorMode::Disabled);
    }
}

ShaderSource FragmentShaderKey::Generate(bool prefer_spirv) const {
    const Pica::Shader::Profile profile = MakeFragmentProfile(input.depth_from_viewport != 0);
    if (prefer_spirv && !input.use_custom_normal &&
        !input.config.UsesSpirvIncompatibleConfig(profile)) {
        return Generator::SPIRV::GenerateFragmentShader(input.config, profile);
    }
    Pica::Shader::UserConfig user_config{};
    user_config.use_custom_normal.Assign(input.use_custom_normal);
    return "#version 460\n" +
           Generator::GLSL::GenerateFragmentShader(input.config, user_config, profile);
}

std::vector<u8> SerializeVertexInput(const Pica::ShaderSetup& setup,
                                     const Generator::PicaVSConfig& config, bool accurate_mul) {
    VertexInputHeader header;
    std::memset(&header, 0, sizeof(header));
    std::memcpy(&header.config, &config.state, sizeof(header.config));
    header.accurate_mul = accurate_mul;
    header.program_words = setup.GetBiggestProgramSize();
    header.swizzle_words = setup.GetBiggestSwizzleSize();

    const std::size_t program_bytes = header.program_words * sizeof(u32);
    const std::size_t swizzle_bytes = header.swizzle_words * sizeof(u32);
    std::vector<u8> out(sizeof(header) + program_bytes + swizzle_bytes);
    std::memcpy(out.data(), &header, sizeof(header));
    std::memcpy(out.data() + sizeof(header), setup.GetProgramCode().data(), program_bytes);
    std::memcpy(out.data() + sizeof(header) + program_bytes, setup.GetSwizzleData().data(),
                swizzle_bytes);
    return out;
}

std::optional<ShaderSource> GenerateVertexSource(const Pica::ShaderSetup& setup,
                                                 const Generator::PicaVSConfig& config,
                                                 bool accurate_mul) {
    Generator::ExtraVSConfig extra{};
    extra.use_clip_planes = false;
    extra.use_geometry_shader = false;
    extra.sanitize_mul = accurate_mul;
    extra.separable_shader = true;
    extra.load_flags.fill(Generator::AttribLoadFlags::Float);

    const std::string body = Generator::GLSL::GenerateVertexShader(setup, config, extra);
    if (body.empty()) {
        return std::nullopt;
    }

    std::string source = "#version 460\n" + body;
    if (const auto block = source.find("    vec4 gl_Position;\n};"); block != std::string::npos) {
        source.insert(block + 22, "    float gl_ClipDistance[8];\n");
        if (const auto end = source.rfind('}'); end != std::string::npos) {
            source.insert(end, "    for (int i = 0; i < 8; ++i) {\n        gl_ClipDistance[i] = 0.0;\n    }\n");
        }
    }
    return source;
}

std::optional<ShaderSource> GenerateVertexSource(std::span<const u8> input) {
    VertexInputHeader header;
    if (input.size() < sizeof(header)) {
        return std::nullopt;
    }
    std::memcpy(&header, input.data(), sizeof(header));
    const std::size_t program_bytes = std::size_t{header.program_words} * sizeof(u32);
    const std::size_t swizzle_bytes = std::size_t{header.swizzle_words} * sizeof(u32);
    if (header.program_words > Pica::MAX_PROGRAM_CODE_LENGTH ||
        header.swizzle_words > Pica::MAX_SWIZZLE_DATA_LENGTH ||
        input.size() != sizeof(header) + program_bytes + swizzle_bytes) {
        return std::nullopt;
    }

    auto program = std::make_unique<Pica::ProgramCode>();
    auto swizzle = std::make_unique<Pica::SwizzleData>();
    std::memcpy(program->data(), input.data() + sizeof(header), program_bytes);
    std::memcpy(swizzle->data(), input.data() + sizeof(header) + program_bytes, swizzle_bytes);
    auto setup = std::make_unique<Pica::ShaderSetup>();
    setup->UpdateProgramCode(*program, header.program_words);
    setup->UpdateSwizzleData(*swizzle, header.swizzle_words);

    Generator::PicaVSConfig config;
    std::memcpy(&config.state, &header.config, sizeof(config.state));
    return GenerateVertexSource(*setup, config, header.accurate_mul != 0);
}

} // namespace Deko3D
