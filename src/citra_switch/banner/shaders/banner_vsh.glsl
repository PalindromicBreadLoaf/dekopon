// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout (location = 0) in vec3 aPosition;
layout (location = 1) in vec3 aNormal;
layout (location = 2) in vec4 aColor;
layout (location = 3) in vec2 aUv0;
layout (location = 4) in vec2 aUv1;
layout (location = 5) in vec2 aUv2;
layout (location = 6) in vec4 aBones;
layout (location = 7) in vec4 aWeights;
layout (location = 8) in vec3 aTangent;

layout (location = 0) out vec4 vColor;
layout (location = 1) out vec3 vNormal;
layout (location = 2) out vec3 vPosition;
layout (location = 3) out vec4 vUv01;
layout (location = 4) out vec2 vUv2;
layout (location = 5) out vec3 vTangent;

layout (std140, binding = 0) uniform Draw {
    vec4 uProjection;      // x scale, y scale, depth scale, depth offset
    vec4 uBones[60];       // Three rows per bone, already in view space.
    vec4 uUvRows[6];       // Two rows per texture coordinate.
    ivec4 uUvSource;       // Vertex attribute feeding each coordinate.
    ivec4 uUvMapping;
    ivec4 uSkin;           // smooth
    vec4 uAmbient;
    vec4 uDiffuse;
    ivec4 uColor;          // vertex colour, hemisphere, occlusion, vertex light count
    vec4 uGround;
    vec4 uSky;
    vec4 uHemisphere;      // direction, lerp
    vec4 uVertexLights[6]; // position, ambient, diffuse
};

vec3 Transform(int bone, vec4 value) {
    return vec3(dot(uBones[bone * 3], value), dot(uBones[bone * 3 + 1], value),
                dot(uBones[bone * 3 + 2], value));
}

vec2 Coordinate(int index, vec2 sphere) {
    int channel = uUvSource[index];
    vec2 source = channel == 0 ? aUv0 : channel == 1 ? aUv1 : aUv2;
    if (uUvMapping[index] == 1 || uUvMapping[index] == 2) {
        source = sphere;
    }
    vec3 homogeneous = vec3(source, 1.0);
    return vec2(dot(uUvRows[index * 2].xyz, homogeneous),
                dot(uUvRows[index * 2 + 1].xyz, homogeneous));
}

void Skin(float index, float weight, inout vec3 position, inout vec3 normal,
          inout vec3 tangent) {
    if (weight > 0.0) {
        int bone = clamp(int(index), 0, 19);
        position += Transform(bone, vec4(aPosition, 1.0)) * weight;
        normal += Transform(bone, vec4(aNormal, 0.0)) * weight;
        tangent += Transform(bone, vec4(aTangent, 0.0)) * weight;
    }
}

vec4 PrimaryColor(vec3 position, vec3 normal) {
    if (uColor.x == 0 && uColor.y == 0 && uColor.w == 0) {
        return max(uDiffuse, 0.0);
    }
    vec4 color = vec4(0.0, 0.0, 0.0, uDiffuse.a);
    if (uColor.x != 0) {
        color = vec4(aColor.rgb * uAmbient.a, aColor.a * uDiffuse.a);
    }
    for (int i = 0; i < uColor.w; ++i) {
        vec4 light = uVertexLights[i * 3];
        vec3 direction = normalize(light.xyz - position * light.w);
        color.rgb += uVertexLights[i * 3 + 1].rgb +
                     uVertexLights[i * 3 + 2].rgb * max(dot(direction, normal), 0.0);
        color.a += uVertexLights[i * 3 + 2].a;
    }
    if (uColor.y != 0) {
        float height = dot(uHemisphere.xyz, normal) * uHemisphere.w + uHemisphere.w;
        vec3 light = mix(uGround.rgb, uSky.rgb, height);
        color.rgb += light * uDiffuse.rgb * (uColor.z != 0 ? color.a : 1.0);
    }
    return max(color, 0.0);
}

void main() {
    vec3 position = vec3(0.0);
    vec3 normal = vec3(0.0);
    vec3 tangent = vec3(0.0);
    if (uSkin.x != 0) {
        Skin(aBones.x, aWeights.x, position, normal, tangent);
        Skin(aBones.y, aWeights.y, position, normal, tangent);
        Skin(aBones.z, aWeights.z, position, normal, tangent);
        Skin(aBones.w, aWeights.w, position, normal, tangent);
    } else {
        Skin(aBones.x, 1.0, position, normal, tangent);
    }

    normal = normalize(normal);
    vec2 sphere = normal.xy * 0.5 + 0.5;
    vUv01 = vec4(Coordinate(0, sphere), Coordinate(1, sphere));
    vUv2 = Coordinate(2, sphere);

    vColor = PrimaryColor(position, normal);
    vNormal = normal;
    if (dot(tangent, tangent) < 1e-8) {
        float scale = 1.0 / max(1.0 + normal.z, 1e-4);
        tangent = vec3(1.0 - normal.x * normal.x * scale, -normal.x * normal.y * scale, -normal.x);
    }
    vTangent = tangent;
    vPosition = position;
    gl_Position = vec4(position.xy * uProjection.xy,
                       position.z * uProjection.z + uProjection.w, -position.z);
}
