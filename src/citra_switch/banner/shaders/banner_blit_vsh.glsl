// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout (location = 0) out vec2 vTexCoord;

void main() {
    vTexCoord = vec2(gl_VertexID & 1, gl_VertexID >> 1);
    gl_Position = vec4(vTexCoord.x * 2.0 - 1.0, 1.0 - vTexCoord.y * 2.0, 0.0, 1.0);
}
