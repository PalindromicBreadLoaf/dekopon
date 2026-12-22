// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout (location = 0) in vec4 vColor;
layout (location = 1) in vec3 vNormal;
layout (location = 2) in vec3 vPosition;
layout (location = 3) in vec4 vUv01;
layout (location = 4) in vec2 vUv2;
layout (location = 5) in vec3 vTangent;

layout (location = 0) out vec4 oColor;

layout (binding = 0) uniform sampler2D uTexture0;
layout (binding = 1) uniform sampler2D uTexture1;
layout (binding = 2) uniform sampler2D uTexture2;

struct Light {
    vec4 position;
    vec4 attenuation;
    vec4 ambient;
    vec4 diffuse;
    vec4 specular0;
    vec4 specular1;
};

layout (std140, binding = 1) uniform MaterialData {
    ivec4 uStages[6];      // sources, operands, combine, scale
    vec4 uConstants[6];
    vec4 uBufferColor;
    ivec4 uMisc;           // buffer update mask, alpha test, wrap modes, flags
    ivec4 uCoords;
    vec4 uBorders[3];
    vec4 uBaseColor;       // emission and ambient terms
    ivec4 uBump;           // mode, texture unit, renormalise
    Light uLights[4];
    ivec4 uLighting;       // light count, fresnel selector, LUT mask, unused
    ivec4 uLutInfo[6];     // input, absolute
    vec4 uLutScale[2];
};

layout (std140, binding = 2) uniform LutData {
    vec4 uLuts[640];       // Six material tables and one attenuation table per light.
};

const int FlagLit = 1;
const int FlagClampHighlight = 2;
const int FlagOpaque = 4;
const int FlagGeometry0 = 8;
const int FlagGeometry1 = 16;
const int FlagMultiply = 32;

float Wrap(int mode, float value) {
    if (mode == 2) {
        return value;
    }
    if (mode == 3) {
        value = 1.0 - abs(mod(value, 2.0) - 1.0);
    }
    return clamp(value, 0.0, 1.0);
}

vec4 Sample(sampler2D tex, int unit, vec2 uv) {
    int wrap = (uMisc.z >> (unit * 4)) & 15;
    int mode_u = wrap & 3;
    int mode_v = (wrap >> 2) & 3;
    if ((mode_u == 1 && (uv.x < 0.0 || uv.x > 1.0)) ||
        (mode_v == 1 && (uv.y < 0.0 || uv.y > 1.0))) {
        return uBorders[unit];
    }
    return texture(tex, vec2(Wrap(mode_u, uv.x), 1.0 - Wrap(mode_v, uv.y)));
}

float Entry(int table, int index) {
    int entry = table * 256 + index;
    return uLuts[entry >> 2][entry & 3];
}

float LookupUnsigned(int table, float value) {
    float position = clamp(value, 0.0, 1.0) * 256.0;
    int index = min(int(position), 255);
    return mix(Entry(table, index), Entry(table, min(index + 1, 255)),
               min(position - float(index), 1.0));
}

float Lookup(int table, float value) {
    float scale = uLutScale[table >> 2][table & 3];
    if (uLutInfo[table].y != 0) {
        return LookupUnsigned(table, value) * scale;
    }
    float position = clamp(value, -1.0, 1.0) * 128.0;
    int index = clamp(int(floor(position)), -128, 127);
    return mix(Entry(table, index & 255), Entry(table, min(index + 1, 127) & 255),
               min(position - float(index), 1.0)) * scale;
}

float LutInput(int table, vec3 normal, vec3 view, vec3 light, vec3 halfway) {
    switch (uLutInfo[table].x) {
    case 0: return dot(normal, halfway);
    case 1: return dot(view, halfway);
    case 2: return dot(normal, view);
    case 3: return dot(light, normal);
    default: return 1.0;
    }
}

vec4 sPrimary, sLitPrimary, sLitSecondary, sTexture0, sTexture1, sTexture2;
vec4 sBuffer, sConstant, sPrevious;

vec3 SurfaceNormal() {
    vec3 normal = normalize(vNormal);
    if (uBump.x != 1) {
        return normal;
    }
    vec3 tint = uBump.y == 0 ? sTexture0.rgb : uBump.y == 1 ? sTexture1.rgb : sTexture2.rgb;
    vec3 bump = tint * 2.0 - 1.0;
    if (uBump.z != 0) {
        bump.z = sqrt(max(1.0 - dot(bump.xy, bump.xy), 0.0));
    }
    vec3 tangent = normalize(vTangent - normal * dot(vTangent, normal));
    return tangent * bump.x + cross(normal, tangent) * bump.y + normal * bump.z;
}

void Lighting() {
    int flags = uMisc.w;
    sLitPrimary = vec4(0.0);
    sLitSecondary = vec4(0.0);
    if ((flags & FlagLit) == 0) {
        return;
    }

    vec3 normal = SurfaceNormal();
    vec3 view = normalize(-vPosition);
    int mask = uLighting.z;
    vec3 diffuse = uBaseColor.rgb;
    vec3 specular = vec3(0.0);
    float fresnel = 1.0;
    for (int i = 0; i < uLighting.x; ++i) {
        vec3 light = uLights[i].position.xyz - vPosition * uLights[i].position.w;
        float distance = length(light);
        light /= max(distance, 1e-6);
        vec3 halfway = light + view;
        float half_square = dot(halfway, halfway);
        halfway = normalize(halfway);
        float incidence = max(dot(normal, light), 0.0);

        float attenuation = 1.0;
        if (uLights[i].attenuation.z != 0.0) {
            attenuation = LookupUnsigned(
                6 + i, distance * uLights[i].attenuation.x + uLights[i].attenuation.y);
        }
        float geometry = half_square > 0.0 ? min(incidence / half_square, 1.0) : 0.0;

        float d0 = (mask & 8) != 0 ? Lookup(3, LutInput(3, normal, view, light, halfway)) : 1.0;
        float d1 = (mask & 16) != 0 ? Lookup(4, LutInput(4, normal, view, light, halfway)) : 1.0;
        vec3 reflection = vec3(1.0);
        if ((mask & 1) != 0) {
            reflection = vec3(Lookup(0, LutInput(0, normal, view, light, halfway)));
        }
        if ((mask & 2) != 0) {
            reflection.g = Lookup(1, LutInput(1, normal, view, light, halfway));
        }
        if ((mask & 4) != 0) {
            reflection.b = Lookup(2, LutInput(2, normal, view, light, halfway));
        }
        if ((mask & 32) != 0) {
            fresnel = Lookup(5, LutInput(5, normal, view, light, halfway));
        }

        vec3 lit = uLights[i].specular0.rgb * d0 *
                       ((flags & FlagGeometry0) != 0 ? geometry : 1.0) +
                   uLights[i].specular1.rgb * reflection * d1 *
                       ((flags & FlagGeometry1) != 0 ? geometry : 1.0);
        if ((flags & FlagClampHighlight) != 0 && incidence == 0.0) {
            lit = vec3(0.0);
        }
        diffuse += (uLights[i].diffuse.rgb * incidence + uLights[i].ambient.rgb) * attenuation;
        specular += lit * attenuation;
    }

    sLitPrimary = vec4(clamp(diffuse, 0.0, 1.0), 1.0);
    sLitSecondary = vec4(clamp(specular, 0.0, 1.0), 1.0);
    if ((mask & 32) != 0) {
        if ((uLighting.y & 1) != 0) {
            sLitPrimary.a = clamp(fresnel, 0.0, 1.0);
        }
        if ((uLighting.y & 2) != 0) {
            sLitSecondary.a = clamp(fresnel, 0.0, 1.0);
        }
    }
}

vec3 ColorOperand(vec4 value, int operand) {
    vec3 result;
    switch (operand >> 1) {
    case 0: result = value.rgb; break;
    case 1: result = value.aaa; break;
    case 2: result = value.rrr; break;
    case 4: result = value.ggg; break;
    case 6: result = value.bbb; break;
    default: result = value.rgb; break;
    }
    return (operand & 1) != 0 ? 1.0 - result : result;
}

float AlphaOperand(vec4 value, int operand) {
    float result;
    switch (operand >> 1) {
    case 0: result = value.a; break;
    case 1: result = value.r; break;
    case 2: result = value.g; break;
    default: result = value.b; break;
    }
    return (operand & 1) != 0 ? 1.0 - result : result;
}

vec3 Combine(int op, vec3 a, vec3 b, vec3 c) {
    switch (op) {
    case 1: return a * b;
    case 2: return a + b;
    case 3: return a + b - 0.5;
    case 4: return mix(b, a, c);
    case 5: return a - b;
    case 6:
    case 7: return vec3(dot(a - 0.5, b - 0.5) * 4.0);
    case 8: return a * b + c;
    case 9: return min(a + b, 1.0) * c;
    default: return a;
    }
}

vec4 Source(int index) {
    switch (index) {
    case 0: return sPrimary;
    case 1: return sLitPrimary;
    case 2: return sLitSecondary;
    case 3: return sTexture0;
    case 4: return sTexture1;
    case 5: return sTexture2;
    case 13: return sBuffer;
    case 14: return sConstant;
    case 15: return sPrevious;
    default: return vec4(0.0);
    }
}

vec3 ColorInput(ivec4 config, int slot) {
    return ColorOperand(Source((config.x >> (slot * 4)) & 15), (config.y >> (slot * 4)) & 15);
}

float AlphaInput(ivec4 config, int slot) {
    return AlphaOperand(Source((config.x >> (16 + slot * 4)) & 15),
                        (config.y >> (12 + slot * 4)) & 7);
}

bool AlphaPasses(float alpha) {
    if ((uMisc.y & 1) == 0) {
        return true;
    }
    int reference = (uMisc.y >> 8) & 255;
    int value = int(round(clamp(alpha, 0.0, 1.0) * 255.0));
    switch ((uMisc.y >> 4) & 7) {
    case 0: return false;
    case 2: return value == reference;
    case 3: return value != reference;
    case 4: return value < reference;
    case 5: return value <= reference;
    case 6: return value > reference;
    case 7: return value >= reference;
    default: return true;
    }
}

void main() {
    int flags = uMisc.w;
    sPrimary = clamp(vColor, 0.0, 1.0);
    vec2 unit2 = uCoords.z == 2 ? vUv2 : vUv01.zw;
    sTexture0 = (uLighting.w & 1) != 0 ? Sample(uTexture0, 0, vUv01.xy) : vec4(0.0);
    sTexture1 = (uLighting.w & 2) != 0 ? Sample(uTexture1, 1, vUv01.zw) : vec4(0.0);
    sTexture2 = (uLighting.w & 4) != 0 ? Sample(uTexture2, 2, unit2) : vec4(0.0);
    Lighting();

    vec4 previous = sPrimary;
    vec4 buffered = vec4(0.0);
    vec4 next_buffer = uBufferColor;
    for (int stage = 0; stage < uCoords.w; ++stage) {
        ivec4 config = uStages[stage];
        sBuffer = buffered;
        sConstant = uConstants[stage];
        sPrevious = previous;

        int color_op = config.z & 15;
        int alpha_op = (config.z >> 16) & 15;
        vec3 rgb = clamp(Combine(color_op, ColorInput(config, 0), ColorInput(config, 1),
                                 ColorInput(config, 2)),
                         0.0, 1.0);
        float a = color_op == 7
                      ? rgb.r
                      : clamp(Combine(alpha_op, vec3(AlphaInput(config, 0)),
                                      vec3(AlphaInput(config, 1)), vec3(AlphaInput(config, 2)))
                                  .x,
                              0.0, 1.0);
        previous.rgb = clamp(rgb * float(1 << min(config.w & 3, 2)), 0.0, 1.0);
        previous.a = clamp(a * float(1 << min((config.w >> 16) & 3, 2)), 0.0, 1.0);

        buffered = next_buffer;
        if ((uMisc.x & (1 << stage)) != 0) {
            next_buffer.rgb = previous.rgb;
        }
        if ((uMisc.x & (16 << stage)) != 0) {
            next_buffer.a = previous.a;
        }
    }

    if (!AlphaPasses(previous.a)) {
        discard;
    }
    oColor = (flags & FlagOpaque) != 0 ? vec4(previous.rgb, 1.0) : previous;
    if ((flags & FlagMultiply) != 0) {
        oColor.a = 1.0 - dot(previous.rgb, vec3(1.0 / 3.0));
    }
}
