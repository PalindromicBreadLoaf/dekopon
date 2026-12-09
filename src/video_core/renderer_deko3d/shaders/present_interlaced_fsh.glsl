// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout (location = 0) in vec2 vTexCoord;
layout (location = 0) out vec4 oColor;

layout (binding = 0) uniform sampler2D uLeft;
layout (binding = 1) uniform sampler2D uRight;

void main() {
    const vec4 left = texture(uLeft, vTexCoord);
    const vec4 right = texture(uRight, vTexCoord);
    oColor = (int(gl_FragCoord.y) & 1) == 0 ? left : right;
}
