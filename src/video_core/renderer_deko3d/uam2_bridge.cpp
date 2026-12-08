// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <uam2rt.h>

#include "video_core/renderer_deko3d/uam_bridge.h"

namespace {

// uam2rt only takes SPIR-V
constexpr char Preamble[] = "#define gl_VertexID gl_VertexIndex\n"
                            "#define gl_InstanceID gl_InstanceIndex\n";

EShLanguage ToGlslangStage(int stage) {
    switch (stage) {
    case UamStage_TessControl:
        return EShLangTessControl;
    case UamStage_TessEval:
        return EShLangTessEvaluation;
    case UamStage_Geometry:
        return EShLangGeometry;
    case UamStage_Fragment:
        return EShLangFragment;
    case UamStage_Compute:
        return EShLangCompute;
    default:
        return EShLangVertex;
    }
}

bool EnsureInitialized() {
    static const bool initialized = glslang::InitializeProcess() && uam2rt_init();
    return initialized;
}

char* DupLog(const std::string& text) {
    char* log = static_cast<char*>(std::malloc(text.size() + 1));
    if (log) {
        std::memcpy(log, text.c_str(), text.size() + 1);
    }
    return log;
}

} // namespace

void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log) {
    *out_size = 0;
    *out_log = nullptr;

    if (!EnsureInitialized()) {
        *out_log = DupLog("glslang or uam2rt failed to initialise");
        return nullptr;
    }

    const EShLanguage lang = ToGlslangStage(stage);
    constexpr EShMessages messages =
        static_cast<EShMessages>(EShMsgDefault | EShMsgSpvRules | EShMsgVulkanRules);

    glslang::TShader shader{lang};
    shader.setStrings(&glsl, 1);
    shader.setPreamble(Preamble);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);

    if (!shader.parse(GetDefaultResources(), 460, ECoreProfile, false, true, messages)) {
        *out_log = DupLog(std::string{shader.getInfoLog()} + shader.getInfoDebugLog());
        return nullptr;
    }

    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        *out_log = DupLog(std::string{program.getInfoLog()} + program.getInfoDebugLog());
        return nullptr;
    }

    std::vector<uint32_t> spirv;
    glslang::SpvOptions options;
    options.validate = false;
    options.optimizeSize = true;
    glslang::GlslangToSpv(*program.getIntermediate(lang), spirv, &options);

    void* const dksh =
        uam2rt_compile_spirv(spirv.data(), spirv.size(), static_cast<Uam2rtStage>(stage), "main",
                             nullptr, 0, out_size, out_log);
    return dksh;
}
