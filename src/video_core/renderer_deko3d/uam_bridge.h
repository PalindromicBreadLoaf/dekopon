// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

constexpr uint32_t UamMaxPerWarpScratch = 32 * 1024;

extern "C" {
// Matches the stage enums of libuamrt and libuam2rt.
enum UamStage {
    UamStage_Vertex = 0,
    UamStage_TessControl = 1,
    UamStage_TessEval = 2,
    UamStage_Geometry = 3,
    UamStage_Fragment = 4,
    UamStage_Compute = 5,
};

// Compiles shaders to DKSH.
void* UamCompileGlsl(const char* glsl, int stage, size_t* out_size, char** out_log);
void* UamCompileSpirv(const uint32_t* words, size_t num_words, int stage, size_t* out_size,
                      char** out_log);
}
