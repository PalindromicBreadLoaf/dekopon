// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout (location = 0) in vec2 vTexCoord;
layout (location = 0) out vec4 oColor;

layout (binding = 0) uniform sampler2D uLeft;
layout (binding = 1) uniform sampler2D uRight;

const mat3 l = mat3( 0.437,  0.449,  0.164,
                    -0.062, -0.062, -0.024,
                    -0.048, -0.050, -0.017);
const mat3 r = mat3(-0.011, -0.032, -0.007,
                     0.377,  0.761,  0.009,
                    -0.026, -0.093,  1.234);

void main() {
    const vec4 left = texture(uLeft, vTexCoord);
    const vec4 right = texture(uRight, vTexCoord);
    oColor = vec4(left.rgb * l + right.rgb * r, left.a);
}
