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
#ifdef __SWITCH2__
#include <uam2rt.h>
#else
#include <uamrt.h>
#include <uamrt_dnro.h>
#endif

#include "video_core/renderer_deko3d/uam_bridge.h"

namespace {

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

bool InitializeBackend() {
#ifdef __SWITCH2__
    return uam2rt_init();
#else
    return uamrt_dnro_load(nullptr) == 0 && uamrt_init();
#endif
}

char* DupLog(const std::string& text) {
    char* log = static_cast<char*>(std::malloc(text.size() + 1));
    if (log) {
        std::memcpy(log, text.c_str(), text.size() + 1);
    }
    return log;
}

bool EnsureInitialized(char** out_log) {
    static const bool initialized = glslang::InitializeProcess() && InitializeBackend();
    if (!initialized) {
        *out_log = DupLog("the shader compiler failed to initialise");
    }
    return initialized;
}

#ifndef __SWITCH2__
uint32_t ScratchPerWarp(const void* dksh) {
    const auto* bytes = static_cast<const char*>(dksh);
    uint32_t program_offset, scratch;
    std::memcpy(&program_offset, bytes + 16, sizeof(program_offset));
    std::memcpy(&scratch, bytes + program_offset + 20, sizeof(scratch));
    return scratch;
}
#endif

void* CompileWords(const uint32_t* words, size_t num_words, int stage, size_t* out_size,
                   char** out_log) {
#ifdef __SWITCH2__
    void* const dksh =
        uam2rt_compile_spirv(words, num_words, static_cast<Uam2rtStage>(stage), "main",
                             nullptr, 0, out_size, out_log);
#else
    void* dksh =
        uamrt_compile_spirv(words, num_words, static_cast<UamrtStage>(stage), "main",
                            nullptr, 0, out_size, out_log);
    if (dksh && ScratchPerWarp(dksh) > UamMaxPerWarpScratch) {
        std::free(*out_log);
        *out_log = DupLog("shader needs more scratch than the queue provides");
        std::free(dksh);
        dksh = nullptr;
    }
#endif
    return dksh;
}

} // namespace

void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log) {
    *out_size = 0;
    *out_log = nullptr;

    if (!EnsureInitialized(out_log)) {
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

    return CompileWords(spirv.data(), spirv.size(), stage, out_size, out_log);
}

void* UamCompileSpirv(const uint32_t* words, size_t num_words, int stage, size_t* out_size,
                      char** out_log) {
    *out_size = 0;
    *out_log = nullptr;
    if (!EnsureInitialized(out_log)) {
        return nullptr;
    }
    return CompileWords(words, num_words, stage, out_size, out_log);
}
