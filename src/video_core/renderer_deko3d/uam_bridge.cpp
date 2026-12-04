// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

// This file is compiled into the isolated uam blob, not into video_core. It is the only part of
// that blob the rest of the backend can reach (see CMakeModules/Uam.cmake).

#include <cstdio>
#include <cstdlib>
#include <cstring>

// clang-format off
#include "tgsi/tgsi_text.h"
#include "tgsi/tgsi_dump.h"
#include "codegen/nv50_ir_driver.h"
#include "glsl_frontend.h"
#include "nv_attributes.h"
#include "nv_shader_header.h"
#include "dksh.h"

#define class struct
#include "compiler_iface.h"
#undef class
// clang-format on

#include "video_core/renderer_deko3d/uam_bridge.h"
#include "video_core/renderer_deko3d/uam_heap.h"

namespace {
thread_local FILE* s_uam_stderr = nullptr;

constexpr uint32_t Align256(uint32_t x) {
    return (x + 0xFF) & ~0xFFu;
}

constexpr uint32_t SHADER_START_OFFSET = 0x80;
constexpr uint32_t SPH_OFFSET = SHADER_START_OFFSET - sizeof(NvShaderHeader);

// Mirrors DekoCompiler::OutputDksh, writing to memory instead of a file.
void* BuildDksh(const DekoCompiler& compiler, size_t* out_size) {
    if (compiler.m_dkph.per_warp_scratch_sz > UamMaxPerWarpScratch) {
        std::fprintf(s_uam_stderr, "shader needs %u bytes of scratch per warp, limit is %u\n",
                     compiler.m_dkph.per_warp_scratch_sz, UamMaxPerWarpScratch);
        return nullptr;
    }

    const bool is_compute = compiler.m_stage == pipeline_stage_compute;
    const uint32_t code_base = is_compute ? 0 : SHADER_START_OFFSET;
    const uint32_t data_off = Align256(code_base + compiler.m_codeSize);

    DkshHeader hdr = {};
    hdr.magic = DKSH_MAGIC;
    hdr.header_sz = sizeof(DkshHeader);
    hdr.control_sz = Align256(sizeof(DkshHeader) + sizeof(DkshProgramHeader));
    hdr.code_sz = data_off + Align256(compiler.m_dataSize);
    hdr.programs_off = sizeof(DkshHeader);
    hdr.num_programs = 1;

    const size_t total = hdr.control_sz + hdr.code_sz;
    auto* blob = static_cast<uint8_t*>(std::calloc(1, total));
    if (!blob)
        return nullptr;

    std::memcpy(blob, &hdr, sizeof(hdr));
    std::memcpy(blob + hdr.programs_off, &compiler.m_dkph, sizeof(DkshProgramHeader));

    uint8_t* code = blob + hdr.control_sz;
    if (!is_compute)
        std::memcpy(code + SPH_OFFSET, &compiler.m_nvsh, sizeof(NvShaderHeader));
    std::memcpy(code + code_base, compiler.m_code, compiler.m_codeSize);
    if (compiler.m_dataSize)
        std::memcpy(code + data_off, compiler.m_data, compiler.m_dataSize);

    *out_size = total;
    return blob;
}

void ReleaseCompilerOutput(DekoCompiler& compiler) {
    std::free(compiler.m_info.bin.code);
    std::free(compiler.m_info.bin.relocData);
    std::free(compiler.m_info.bin.fixupData);
    std::free(compiler.m_info.bin.syms);

    compiler.m_info.bin.code = nullptr;
    compiler.m_info.bin.relocData = nullptr;
    compiler.m_info.bin.fixupData = nullptr;
    compiler.m_info.bin.syms = nullptr;
    compiler.m_code = nullptr;
}
} // namespace

// compiler_iface's call to nv50_ir_generate_code is linked to this (ld --wrap).
extern "C" int __real_nv50_ir_generate_code(nv50_ir_prog_info* info);

extern "C" int __wrap_nv50_ir_generate_code(nv50_ir_prog_info* info) {
    UamHeapBegin();
    int ret = __real_nv50_ir_generate_code(info);
    const bool had_code = info->bin.code != nullptr;
    info->bin.code = static_cast<uint32_t*>(UamHeapExport(info->bin.code));
    info->bin.relocData = UamHeapExport(info->bin.relocData);
    info->bin.fixupData = UamHeapExport(info->bin.fixupData);
    info->bin.syms = static_cast<nv50_ir_prog_symbol*>(UamHeapExport(info->bin.syms));
    UamHeapEnd();
    if (had_code && !info->bin.code && ret >= 0) {
        ret = -1;
    }
    return ret;
}

extern "C" FILE* UamGetStderr() {
    return s_uam_stderr ? s_uam_stderr : UamGetSystemStderr();
}

// compiler_iface.cpp is compiled with the two glsl_frontend entry points redirected here.
void UamFrontendInitOnce() {
    static bool initialized = false;
    if (!initialized) {
        glsl_frontend_init();
        initialized = true;
    }
}

void UamFrontendExitOnce() {}

void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log) {
    *out_size = 0;
    *out_log = nullptr;

    char* log_buffer = nullptr;
    size_t log_length = 0;
    FILE* log = open_memstream(&log_buffer, &log_length);
    if (!log)
        return nullptr;

    void* dksh = nullptr;
    s_uam_stderr = log;
    {
        DekoCompiler compiler{static_cast<pipeline_stage>(stage)};
        if (compiler.CompileGlsl(glsl))
            dksh = BuildDksh(compiler, out_size);
        ReleaseCompilerOutput(compiler);
    }
    s_uam_stderr = nullptr;

    std::fclose(log);
    *out_log = log_buffer;

    return dksh;
}
