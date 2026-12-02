// Copyright 2017 Citra Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <span>
#include "common/common_types.h"
#include "common/vector_math.h"

namespace Pica::Texture {

Common::Vec3<u8> SampleETC1Subtile(u64 value, unsigned int x, unsigned int y);

/// Writes all 16 texels as RGBA8 words with alpha 255.
void DecodeETC1Subtile(u64 value, std::span<u32, 16> texels);

} // namespace Pica::Texture
