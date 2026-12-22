// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

// Many thanks to gdkchan for SPICA. Almost all of this
// was taken directly from that.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

#include "citra_switch/banner/banner_file.h"
#include "video_core/texture/texture_decode.h"

namespace SwitchFrontend::Banner {

namespace {

constexpr std::uint32_t TypeSkeletalModel = 0x40000092;
constexpr std::uint32_t TypeAttribute = 0x40000001;
constexpr std::uint32_t TypeInterleaved = 0x40000002;
constexpr std::uint32_t TypeFixedAttribute = 0x80000000;
constexpr std::uint32_t TypeFragmentLight = 0x400000a2;
constexpr std::uint32_t TypeHemisphereLight = 0x40000122;
constexpr std::uint32_t TypeVertexLight = 0x40000222;
constexpr std::uint32_t TypeAmbientLight = 0x40000422;
constexpr std::uint32_t TypeImageTexture = 0x20000011;

constexpr std::uint32_t MaxCount = 0x1000;
constexpr std::uint32_t MaxElements = 0x40000;

enum Attribute : std::uint32_t {
    Position,
    Normal,
    Tangent,
    Color,
    TexCoord0,
    TexCoord1,
    TexCoord2,
    BoneIndex,
    BoneWeight,
};

struct File {
    std::span<const std::uint8_t> data;

    std::uint32_t U8(std::size_t offset) const {
        return offset < data.size() ? data[offset] : 0;
    }
    std::uint32_t U16(std::size_t offset) const {
        return U8(offset) | U8(offset + 1) << 8;
    }
    std::uint32_t U32(std::size_t offset) const {
        return U16(offset) | U16(offset + 2) << 16;
    }
    float F32(std::size_t offset) const {
        const std::uint32_t raw = U32(offset);
        float value;
        std::memcpy(&value, &raw, sizeof(value));
        return std::isfinite(value) ? value : 0.0f;
    }
    std::size_t Ptr(std::size_t offset) const {
        const std::uint32_t relative = U32(offset);
        if (relative == 0) {
            return 0;
        }
        const std::uint32_t target = static_cast<std::uint32_t>(offset) + relative;
        return target < data.size() ? target : 0;
    }
    std::string String(std::size_t offset) const {
        std::string out;
        const std::size_t start = Ptr(offset);
        for (std::size_t i = start; start != 0 && i < data.size() && data[i] != 0; ++i) {
            out.push_back(static_cast<char>(data[i]));
        }
        return out;
    }
    Vec3 V3(std::size_t offset) const {
        return {F32(offset), F32(offset + 4), F32(offset + 8)};
    }
    Vec4 V4(std::size_t offset) const {
        return {F32(offset), F32(offset + 4), F32(offset + 8), F32(offset + 12)};
    }
    Vec4 Rgba(std::size_t offset) const {
        return {U8(offset) / 255.0f, U8(offset + 1) / 255.0f, U8(offset + 2) / 255.0f,
                U8(offset + 3) / 255.0f};
    }
    Matrix Mtx(std::size_t offset) const {
        Matrix out;
        for (std::size_t i = 0; i < 12; ++i) {
            out.m[i] = F32(offset + i * 4);
        }
        return out;
    }
    std::uint32_t Count(std::size_t offset) const {
        return std::min(U32(offset), MaxCount);
    }
};

// Offsets of the values of a {count, pointer} dictionary.
std::vector<std::size_t> Dictionary(const File& file, std::size_t offset) {
    const std::uint32_t count = file.Count(offset);
    const std::size_t dict = file.Ptr(offset + 4);
    std::vector<std::size_t> out;
    if (dict == 0) {
        return out;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t node = dict + 0x1C + i * 16;
        out.push_back(file.Ptr(node + 12));
    }
    return out;
}

// Targets of a {count, pointer} list of pointers.
std::vector<std::size_t> PointerList(const File& file, std::size_t offset) {
    const std::uint32_t count = file.Count(offset);
    const std::size_t list = file.Ptr(offset + 4);
    std::vector<std::size_t> out;
    if (list == 0) {
        return out;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        if (const std::size_t target = file.Ptr(list + i * 4)) {
            out.push_back(target);
        }
    }
    return out;
}

// Flattens a PICA command list into register writes.
std::map<std::uint32_t, std::uint32_t> Commands(const File& file, std::size_t offset,
                                                std::size_t words) {
    std::map<std::uint32_t, std::uint32_t> out;
    std::size_t i = 0;
    while (i + 1 < words) {
        std::uint32_t value = file.U32(offset + i * 4);
        const std::uint32_t header = file.U32(offset + (i + 1) * 4);
        std::uint32_t reg = header & 0xFFFF;
        const std::uint32_t extra = (header >> 20) & 0xFF;
        const bool consecutive = (header >> 31) != 0;
        out[reg] = value;
        i += 2;
        for (std::uint32_t n = 0; n < extra && i < words; ++n, ++i) {
            out[consecutive ? ++reg : reg] = file.U32(offset + i * 4);
        }
        i += i & 1;
    }
    return out;
}

bool DecodeTexture(const File& file, std::size_t object, Texture& out) {
    if (file.U32(object) != TypeImageTexture) {
        return false;
    }
    const std::uint32_t height = file.U32(object + 0x18);
    const std::uint32_t width = file.U32(object + 0x1C);
    const std::uint32_t format = file.U32(object + 0x34);
    const std::size_t image = file.Ptr(object + 0x38);
    if (image == 0 || width < 8 || height < 8 || width > 1024 || height > 1024 || width % 8 ||
        height % 8 || format > 13) {
        return false;
    }
    const std::size_t size = file.U32(image + 8);
    const std::size_t pixels = file.Ptr(image + 12);

    Pica::Texture::TextureInfo info{};
    info.width = width;
    info.height = height;
    info.format = static_cast<Pica::TexturingRegs::TextureFormat>(format);
    info.SetDefaultStride();
    const std::size_t needed = static_cast<std::size_t>(info.stride) * (height / 8);
    if (pixels == 0 || needed > size || needed > file.data.size() - pixels) {
        return false;
    }

    out.name = file.String(object + 0xC);
    out.width = width;
    out.height = height;
    out.rgba.resize(std::size_t{width} * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto texel = Pica::Texture::LookupTexture(file.data.data() + pixels, x, y, info);
            std::uint8_t* const dst = &out.rgba[(y * width + x) * 4];
            dst[0] = texel.r();
            dst[1] = texel.g();
            dst[2] = texel.b();
            dst[3] = texel.a();
        }
    }
    return true;
}

struct TextureTable {
    Scene& scene;
    const File& file;
    std::map<std::size_t, int> by_offset;

    int Resolve(std::size_t object) {
        if (object == 0) {
            return -1;
        }
        if (file.U32(object) != TypeImageTexture) {
            const std::string name = file.String(object + 0x18);
            for (std::size_t i = 0; i < scene.textures.size(); ++i) {
                if (scene.textures[i].name == name) {
                    return static_cast<int>(i);
                }
            }
            object = file.Ptr(object + 0x1C);
        }
        if (const auto it = by_offset.find(object); it != by_offset.end()) {
            return it->second;
        }
        Texture texture;
        int index = -1;
        if (object != 0 && DecodeTexture(file, object, texture)) {
            index = static_cast<int>(scene.textures.size());
            scene.textures.push_back(std::move(texture));
        }
        by_offset.emplace(object, index);
        return index;
    }
};

float Float20(std::uint32_t raw) {
    if ((raw & 0x7FFFF) == 0) {
        return 0;
    }
    const float mantissa = 1.0f + (raw & 0xFFF) / 4096.0f;
    const float value = std::ldexp(mantissa, static_cast<int>((raw >> 12) & 0x7F) - 63);
    return (raw & 0x80000) != 0 ? -value : value;
}

void ParseLutSampler(const File& file, std::size_t sampler_ref,
                     const std::vector<std::size_t>& tables, Lut& lut) {
    const std::string table_name = file.String(sampler_ref + 4);
    const std::string sampler_name = file.String(sampler_ref + 8);
    for (const std::size_t table : tables) {
        if (file.String(table + 0xC) != table_name) {
            continue;
        }
        for (const std::size_t sampler : Dictionary(file, table + 0x18)) {
            if (file.String(sampler + 4) != sampler_name) {
                continue;
            }
            const std::size_t words = std::min<std::size_t>(file.U32(sampler + 12), 0x1000) / 4;
            const std::size_t commands = file.Ptr(sampler + 16);
            lut.present = commands != 0;
            lut.absolute = file.U32(sampler + 8) != 0;
            std::size_t index = 0;
            for (std::size_t i = 0; i + 1 < words;) {
                const std::uint32_t header = file.U32(commands + (i + 1) * 4);
                const std::uint32_t reg = header & 0xFFFF;
                const std::uint32_t extra = (header >> 20) & 0xFF;
                for (std::uint32_t n = 0; n <= extra && i + (n ? 1 : 0) + n < words; ++n) {
                    const std::uint32_t value = file.U32(commands + (n == 0 ? i : i + 1 + n) * 4);
                    if (reg == 0x1C5) {
                        index = value & 0xFF;
                    } else if (reg >= 0x1C8 && reg <= 0x1CF && index < 256) {
                        lut.table[index++] = (value & 0xFFF) / 4095.0f;
                    }
                }
                i += 2 + extra;
                i += i & 1;
            }
        }
    }
}

void ParseLutRef(const File& file, std::size_t ref, const std::vector<std::size_t>& tables,
                 Lut& lut) {
    const std::size_t sampler_ref = file.Ptr(ref + 8);
    if (sampler_ref == 0) {
        return;
    }
    lut.input = file.U32(ref);
    static constexpr std::array<float, 8> scales{1, 2, 4, 8, 1, 1, 0.25f, 0.5f};
    lut.scale = scales[file.U32(ref + 4) & 7];
    ParseLutSampler(file, sampler_ref, tables, lut);
}

void ParseMaterial(const File& file, std::size_t at, const std::vector<std::size_t>& luts,
                   TextureTable& textures, Material& out) {
    out.name = file.String(at + 0xC);
    out.flags = file.U32(at + 0x18);
    out.tex_coord_config = file.U32(at + 0x1C);
    out.translucency = file.U32(at + 0x20);
    for (std::size_t i = 0; i < out.colors.size(); ++i) {
        out.colors[i] = file.V4(at + 0x24 + i * 16);
    }
    out.culling = file.U32(at + 0x108);

    const std::uint32_t depth_flags = file.U32(at + 0x118);
    const auto depth = Commands(file, at + 0x11C, 4);
    if (const auto it = depth.find(0x107); it != depth.end()) {
        out.depth_test = (it->second & 1) != 0;
        out.depth_func = (it->second >> 4) & 7;
    }
    out.depth_write = (depth_flags & 2) != 0;
    out.blend_mode = file.U32(at + 0x12C);
    const auto blend = Commands(file, at + 0x140, 6);
    if (const auto it = blend.find(0x101); it != blend.end()) {
        out.blend_config = it->second;
    }
    if (const auto it = blend.find(0x103); it != blend.end()) {
        for (int i = 0; i < 4; ++i) {
            out.blend_color[i] = ((it->second >> (i * 8)) & 0xFF) / 255.0f;
        }
    }

    const std::uint32_t coord_count = std::min<std::uint32_t>(file.U32(at + 0x168), 3);
    for (std::uint32_t i = 0; i < 3; ++i) {
        const std::size_t entry = at + 0x16C + i * 0x58;
        TexCoord& coord = out.tex_coords[i];
        coord.source = file.U32(entry);
        coord.mapping = file.U32(entry + 4);
        coord.transform = file.U32(entry + 12);
        if (i < coord_count) {
            coord.scale = {file.F32(entry + 16), file.F32(entry + 20)};
            coord.rotation = file.F32(entry + 24);
            coord.translation = {file.F32(entry + 28), file.F32(entry + 32)};
        }
    }

    for (std::uint32_t i = 0; i < 3; ++i) {
        const std::size_t mapper = file.Ptr(at + 0x274 + i * 4);
        if (mapper == 0) {
            continue;
        }
        TexMapper& dst = out.mappers[i];
        dst.texture = textures.Resolve(file.Ptr(mapper + 8));
        const auto regs = Commands(file, mapper + 0x10, 14);
        const std::uint32_t base = i == 0 ? 0x81 : 0x91 + (i - 1) * 8;
        if (const auto it = regs.find(base); it != regs.end()) {
            for (int c = 0; c < 4; ++c) {
                dst.border[c] = ((it->second >> (c * 8)) & 0xFF) / 255.0f;
            }
        }
        if (const auto it = regs.find(base + 2); it != regs.end()) {
            dst.linear = (it->second & 2) != 0;
            dst.wrap_v = (it->second >> 8) & 3;
            dst.wrap_u = (it->second >> 12) & 3;
        }
    }

    out.light_set = file.U32(at + 0x298);

    const std::size_t shader = file.Ptr(at + 0x288);
    if (shader == 0) {
        return;
    }
    out.fragment_flags = file.U32(shader + 0x10);
    out.light_layer = file.U32(shader + 0x14);
    out.fresnel_selector = file.U32(shader + 0x18);
    out.bump_texture = file.U32(shader + 0x1C);
    out.bump_mode = file.U32(shader + 0x20);
    out.bump_renormalize = file.U32(shader + 0x24) != 0;
    if (const std::size_t refs = file.Ptr(shader + 0x28)) {
        for (std::size_t i = 0; i < NumLuts; ++i) {
            if (const std::size_t ref = file.Ptr(refs + i * 4)) {
                ParseLutRef(file, ref, luts, out.luts[i]);
            }
        }
    }
    for (std::size_t i = 0; i < out.stages.size(); ++i) {
        static constexpr std::array<std::uint32_t, 6> bases{0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
        const std::size_t entry = shader + 0x2C + i * 28;
        const auto regs = Commands(file, entry + 4, 6);
        const auto reg = [&](std::uint32_t index) {
            const auto it = regs.find(bases[i] + index);
            return it != regs.end() ? it->second : 0u;
        };
        out.stages[i] = {reg(0), reg(1), reg(2), reg(4), file.U32(entry)};
    }
    const auto alpha = Commands(file, shader + 0xD4, 2);
    if (const auto it = alpha.find(0x104); it != alpha.end()) {
        out.alpha_test = it->second;
    }
    const auto buffer = Commands(file, shader + 0xDC, 6);
    if (const auto it = buffer.find(0xE0); it != buffer.end()) {
        out.buffer_update = (it->second >> 8) & 0xFF;
    }
    if (const auto it = buffer.find(0xFD); it != buffer.end()) {
        for (int i = 0; i < 4; ++i) {
            out.buffer_color[i] = ((it->second >> (i * 8)) & 0xFF) / 255.0f;
        }
    }
}

// The components of one vertex attribute.
void ReadAttribute(const File& file, std::size_t at, std::size_t stride, std::size_t base,
                   std::size_t size, std::vector<Vertex>& vertices, const Vec3& position_offset) {
    const std::uint32_t name = file.U32(at + 4);
    const std::uint32_t format = file.U32(at + 0x24);
    const std::uint32_t elements = std::min<std::uint32_t>(file.U32(at + 0x28), 4);
    const float scale = file.F32(at + 0x2C);
    const std::size_t width = format == 0x1406 ? 4 : format == 0x1402 ? 2 : 1;
    if (stride == 0) {
        stride = width * elements;
    }
    if (elements == 0 || stride == 0 || size / stride > 0x10000) {
        return;
    }
    const std::size_t count = size / stride;
    if (vertices.size() < count) {
        vertices.resize(count);
    }

    for (std::size_t v = 0; v < count; ++v) {
        Vec4 value{0, 0, 0, 1};
        for (std::uint32_t c = 0; c < elements; ++c) {
            const std::size_t src = base + v * stride + c * width;
            switch (format) {
            case 0x1400:
                value[c] = static_cast<std::int8_t>(file.U8(src));
                break;
            case 0x1401:
                value[c] = static_cast<float>(file.U8(src));
                break;
            case 0x1402:
                value[c] = static_cast<std::int16_t>(file.U16(src));
                break;
            default:
                value[c] = file.F32(src);
                break;
            }
            value[c] *= scale;
        }
        Vertex& vertex = vertices[v];
        switch (name) {
        case Position:
            vertex.position = {value[0] + position_offset[0], value[1] + position_offset[1],
                               value[2] + position_offset[2]};
            break;
        case Normal:
            vertex.normal = {value[0], value[1], value[2]};
            break;
        case Tangent:
            vertex.tangent = {value[0], value[1], value[2]};
            break;
        case Color:
            vertex.color = value;
            break;
        case TexCoord0:
        case TexCoord1:
        case TexCoord2:
            vertex.uv[name - TexCoord0] = {value[0], value[1]};
            break;
        case BoneIndex:
            vertex.bones = {value[0], elements > 1 ? value[1] : 0, elements > 2 ? value[2] : 0,
                            elements > 3 ? value[3] : 0};
            break;
        case BoneWeight:
            vertex.weights = {value[0], elements > 1 ? value[1] : 0, elements > 2 ? value[2] : 0,
                              elements > 3 ? value[3] : 0};
            break;
        default:
            break;
        }
    }
}

void ApplyFixedAttribute(const File& file, std::size_t at, std::vector<Vertex>& vertices) {
    const std::uint32_t name = file.U32(at + 4);
    const std::uint32_t count = std::min<std::uint32_t>(file.U32(at + 0x18), 4);
    const std::size_t values = file.Ptr(at + 0x1C);
    Vec4 value{0, 0, 0, name == Color ? 1.0f : 0.0f};
    for (std::uint32_t i = 0; i < count; ++i) {
        value[i] = file.F32(values + i * 4);
    }
    for (Vertex& vertex : vertices) {
        if (name == Color) {
            vertex.color = value;
        } else if (name == BoneIndex) {
            vertex.bones = value;
        } else if (name == BoneWeight) {
            vertex.weights = value;
        } else if (name == Normal) {
            vertex.normal = {value[0], value[1], value[2]};
        }
    }
}

void ParseShape(const File& file, std::size_t at, Shape& out) {
    const Vec3 offset = file.V3(at + 0x20);
    const auto buffers = PointerList(file, at + 0x38);
    const auto note_color = [&](std::size_t attribute) {
        out.has_color = out.has_color || file.U32(attribute + 4) == Color;
    };
    for (const std::size_t buffer : buffers) {
        const std::uint32_t type = file.U32(buffer);
        if (type == TypeAttribute || type == TypeInterleaved) {
            const std::size_t size = file.U32(buffer + 0x14);
            const std::size_t data = file.Ptr(buffer + 0x18);
            if (data == 0 || size > file.data.size() - data) {
                continue;
            }
            if (type == TypeAttribute) {
                note_color(buffer);
                ReadAttribute(file, buffer, 0, data, size, out.vertices, offset);
                continue;
            }
            const std::size_t stride = file.U32(buffer + 0x24);
            if (stride == 0) {
                continue;
            }
            for (const std::size_t attribute : PointerList(file, buffer + 0x28)) {
                note_color(attribute);
                ReadAttribute(file, attribute, stride, data + file.U32(attribute + 0x30), size,
                              out.vertices, offset);
            }
        }
    }
    for (const std::size_t buffer : buffers) {
        if (file.U32(buffer) == TypeFixedAttribute) {
            note_color(buffer);
            ApplyFixedAttribute(file, buffer, out.vertices);
        }
    }

    if (out.vertices.empty()) {
        return;
    }

    for (const std::size_t sub : PointerList(file, at + 0x2C)) {
        SubMesh mesh;
        const std::uint32_t bone_count = std::min<std::uint32_t>(file.U32(sub), MaxBonesPerSubMesh);
        const std::size_t bones = file.Ptr(sub + 4);
        for (std::uint32_t i = 0; i < bone_count; ++i) {
            mesh.bones.push_back(file.U32(bones + i * 4));
        }
        mesh.smooth = file.U32(sub + 8) == 2;
        mesh.first_index = static_cast<std::uint32_t>(out.indices.size());
        for (const std::size_t face : PointerList(file, sub + 0xC)) {
            for (const std::size_t descriptor : PointerList(file, face)) {
                const bool wide = file.U32(descriptor) == 0x1403;
                const std::uint32_t mode = file.U8(descriptor + 4);
                const std::size_t size = file.U32(descriptor + 8);
                const std::size_t data = file.Ptr(descriptor + 12);
                if (data == 0 || size > file.data.size() - data ||
                    out.indices.size() >= MaxElements) {
                    continue;
                }
                const std::size_t count = std::min<std::size_t>(size / (wide ? 2 : 1), MaxElements);
                const auto index = [&](std::size_t i) {
                    const auto value = static_cast<std::uint16_t>(wide ? file.U16(data + i * 2)
                                                                       : file.U8(data + i));
                    return value < out.vertices.size() ? value : std::uint16_t{0};
                };
                const auto triangle = [&](std::size_t a, std::size_t b, std::size_t c) {
                    out.indices.insert(out.indices.end(), {index(a), index(b), index(c)});
                };
                if (mode == 1) {
                    for (std::size_t i = 0; i + 2 < count; ++i) {
                        triangle(i + (i & 1), i + 1 - (i & 1), i + 2);
                    }
                } else if (mode == 2) {
                    for (std::size_t i = 1; i + 1 < count; ++i) {
                        triangle(0, i, i + 1);
                    }
                } else {
                    for (std::size_t i = 0; i + 2 < count; i += 3) {
                        triangle(i, i + 1, i + 2);
                    }
                }
            }
        }
        mesh.index_count = static_cast<std::uint32_t>(out.indices.size()) - mesh.first_index;
        for (std::size_t i = mesh.first_index; i < out.indices.size(); ++i) {
            for (int axis = 0; axis < 3; ++axis) {
                mesh.center[axis] += out.vertices[out.indices[i]].position[axis] / mesh.index_count;
            }
        }
        if (mesh.index_count != 0) {
            out.sub_meshes.push_back(std::move(mesh));
        }
    }
}

void ParseModel(const File& file, std::size_t at, const std::vector<std::size_t>& luts,
                TextureTable& textures, Scene& scene) {
    scene.model_transform = Compose(file.V3(at + 0x30), file.V3(at + 0x3C), file.V3(at + 0x48));

    for (const std::size_t material : Dictionary(file, at + 0xBC)) {
        scene.materials.emplace_back();
        ParseMaterial(file, material, luts, textures, scene.materials.back());
    }
    for (const std::size_t shape : PointerList(file, at + 0xC4)) {
        scene.shapes.emplace_back();
        ParseShape(file, shape, scene.shapes.back());
    }

    std::vector<std::pair<std::string, bool>> nodes;
    const std::uint32_t node_count = file.Count(at + 0xCC);
    for (const std::size_t node : Dictionary(file, at + 0xCC)) {
        if (nodes.size() < node_count) {
            nodes.emplace_back(file.String(node), file.U32(node + 4) != 0);
        }
    }

    for (const std::size_t mesh : PointerList(file, at + 0xB4)) {
        Mesh out;
        out.shape = file.U32(mesh + 0x18);
        out.material = file.U32(mesh + 0x1C);
        out.visible = file.U8(mesh + 0x24) != 0;
        out.priority = file.U8(mesh + 0x25);
        const auto node = static_cast<std::int16_t>(file.U16(mesh + 0x26));
        if (node >= 0 && static_cast<std::size_t>(node) < nodes.size()) {
            out.node = nodes[node].first;
            out.visible = out.visible && nodes[node].second;
        }
        if (out.shape < scene.shapes.size() && out.material < scene.materials.size()) {
            scene.meshes.push_back(std::move(out));
        }
    }
    if (file.U32(at) != TypeSkeletalModel) {
        return;
    }
    const std::size_t skeleton = file.Ptr(at + 0xE0);
    if (skeleton == 0) {
        return;
    }
    const std::vector<std::size_t> bones = Dictionary(file, skeleton + 0x18);
    scene.bones.resize(bones.size());
    for (const std::size_t bone : bones) {
        const std::uint32_t index = file.U32(bone + 8);
        if (bone == 0 || index >= scene.bones.size()) {
            continue;
        }
        Bone& out = scene.bones[index];
        out.name = file.String(bone);
        out.parent = static_cast<int>(file.U32(bone + 0xC));
        out.scale = file.V3(bone + 0x20);
        out.rotation = file.V3(bone + 0x2C);
        out.translation = file.V3(bone + 0x38);
        out.inverse_bind = file.Mtx(bone + 0xA4);
        out.billboard = file.U32(bone + 0xD4);
    }
}

void ParseCurveGroup(const File& file, std::size_t at, Curve& curve) {
    curve.pre_repeat = static_cast<std::uint8_t>(file.U8(at + 8));
    curve.post_repeat = static_cast<std::uint8_t>(file.U8(at + 9));
    if (file.U32(at + 0xC) & 2) {
        curve.keys.push_back({0, file.F32(at + 0x10), 0, 0});
        return;
    }
    const std::uint32_t segments = std::min<std::uint32_t>(file.U32(at + 0x10), 64);
    for (std::uint32_t s = 0; s < segments; ++s) {
        const std::size_t segment = file.Ptr(at + 0x14 + s * 4);
        if (segment == 0) {
            continue;
        }
        const float start = file.F32(segment);
        const std::uint32_t format = file.U32(segment + 8);
        const std::uint32_t count = std::min<std::uint32_t>(file.U32(segment + 12), 0x4000);
        const std::uint32_t quantization = (format >> 5) & 7;
        if (quantization >= 6) {
            curve.type = (format & 4) ? Curve::Type::Linear : Curve::Type::Step;
        }
        std::size_t pos = segment + 0x14;
        float value_scale = 1, value_offset = 0;
        if (quantization != 0 && quantization != 3 && quantization != 6) {
            value_scale = file.F32(pos);
            value_offset = file.F32(pos + 4);
            pos += 8;
        }
        const auto signed12 = [](std::uint32_t v) { return static_cast<int>(v << 20) >> 20; };
        for (std::uint32_t i = 0; i < count; ++i) {
            Key key;
            switch (quantization) {
            case 0:
                key = {file.F32(pos), file.F32(pos + 4), file.F32(pos + 8), file.F32(pos + 12)};
                pos += 16;
                break;
            case 1: {
                const std::uint32_t packed = file.U32(pos);
                key = {static_cast<float>(packed & 0xFFF), static_cast<float>(packed >> 12),
                       static_cast<std::int16_t>(file.U16(pos + 4)) / 256.0f,
                       static_cast<std::int16_t>(file.U16(pos + 6)) / 256.0f};
                pos += 8;
                break;
            }
            case 2: {
                const std::uint32_t slopes = file.U16(pos + 3) | file.U8(pos + 5) << 16;
                key = {static_cast<float>(file.U8(pos)), static_cast<float>(file.U16(pos + 1)),
                       signed12(slopes) / 32.0f, signed12(slopes >> 12) / 32.0f};
                pos += 6;
                break;
            }
            case 3: {
                const float slope = file.F32(pos + 8);
                key = {file.F32(pos), file.F32(pos + 4), slope, slope};
                pos += 12;
                break;
            }
            case 4: {
                const float slope = static_cast<std::int16_t>(file.U16(pos + 4)) / 256.0f;
                key = {file.U16(pos) / 32.0f, static_cast<float>(file.U16(pos + 2)), slope, slope};
                pos += 6;
                break;
            }
            case 5: {
                const std::uint32_t packed = file.U16(pos + 1) | file.U8(pos + 3) << 16;
                const float slope = signed12(packed >> 12) / 32.0f;
                key = {static_cast<float>(file.U8(pos)), static_cast<float>(packed & 0xFFF), slope,
                       slope};
                pos += 4;
                break;
            }
            case 6:
                key = {file.F32(pos), file.F32(pos + 4), 0, 0};
                pos += 8;
                break;
            default: {
                const std::uint32_t packed = file.U32(pos);
                key = {static_cast<float>(packed & 0xFFF), static_cast<float>(packed >> 12), 0, 0};
                pos += 4;
                break;
            }
            }
            key.frame += start;
            key.value = key.value * value_scale + value_offset;
            curve.keys.push_back(key);
        }
    }
    std::stable_sort(curve.keys.begin(), curve.keys.end(),
                     [](const Key& a, const Key& b) { return a.frame < b.frame; });
}

void ParseChannel(const File& file, std::size_t slot, bool constant, Curve& curve) {
    if (constant) {
        curve.keys.push_back({0, file.F32(slot), 0, 0});
    } else if (const std::size_t group = file.Ptr(slot)) {
        ParseCurveGroup(file, group, curve);
    }
}

void ParseElement(const File& file, std::size_t at, TextureTable& textures, AnimElement& out) {
    const std::uint32_t flags = file.U32(at);
    out.name = file.String(at + 4);
    out.type = static_cast<ElementType>(file.U32(at + 0x10));
    const std::size_t content = at + 0x14;

    const auto vector = [&](std::uint32_t axes) {
        for (std::uint32_t i = 0; i < axes; ++i) {
            if (!(flags & (1u << (axes + i)))) {
                ParseChannel(file, content + i * 4, flags & (1u << i), out.curves[i]);
            }
        }
    };

    switch (out.type) {
    case ElementType::Float:
        vector(1);
        break;
    case ElementType::Vector2:
        vector(2);
        break;
    case ElementType::Vector3:
        vector(3);
        break;
    case ElementType::Color:
        vector(4);
        break;
    case ElementType::Transform:
        // Slots 0..2 scale, 3..5 rotation, 6 unused, 7..9 translation.
        for (std::uint32_t i = 0; i < 10; ++i) {
            if (i != 6 && !(flags & (1u << (16 + i)))) {
                ParseChannel(file, content + i * 4, flags & (1u << (6 + i)),
                             out.curves[i < 6 ? i : i - 1]);
            }
        }
        break;
    case ElementType::Texture: {
        if (const std::size_t curve = file.Ptr(content)) {
            if (!(flags & 2)) {
                ParseChannel(file, content, flags & 1, out.curves[0]);
            }
        }
        for (const std::size_t texture : PointerList(file, content + 4)) {
            out.textures.push_back(textures.Resolve(texture));
        }
        break;
    }
    case ElementType::QuatTransform:
        for (std::uint32_t element = 0; element < 3; ++element) {
            // Stored rotation, translation, scale.
            const std::size_t curve = file.Ptr(content + element * 4);
            const std::uint32_t bit = element == 0 ? 1 : element == 1 ? 0 : 2;
            if (curve == 0 || (flags & (1u << (3 + bit)))) {
                continue;
            }
            const float start = file.F32(curve);
            const float end = file.F32(curve + 4);
            const bool constant = file.U32(curve + 12) != 0;
            const std::size_t count =
                constant ? 1 : static_cast<std::size_t>(std::clamp(end - start, 0.0f, 4096.0f));
            out.start_frame = start;
            std::size_t pos = curve + 16;
            for (std::size_t i = 0; i < count; ++i) {
                if (element == 0) {
                    out.rotations.push_back(file.V4(pos));
                    pos += 20;
                } else {
                    (element == 1 ? out.translations : out.scales).push_back(file.V3(pos));
                    pos += 16;
                }
            }
        }
        break;
    case ElementType::MatrixTransform: {
        out.start_frame = file.F32(content);
        const std::uint32_t count = std::min<std::uint32_t>(file.U32(content + 12), 4096);
        const std::size_t frames = file.Ptr(content + 16);
        for (std::uint32_t i = 0; frames != 0 && i < count; ++i) {
            out.matrices.push_back(file.Mtx(frames + i * 48));
        }
        break;
    }
    default:
        break;
    }
}

void ParseAnimation(const File& file, std::size_t table, TextureTable& textures, Animation& out) {
    const auto animations = Dictionary(file, table);
    if (animations.empty() || animations.front() == 0) {
        return;
    }
    const std::size_t at = animations.front();
    out.loop = file.U32(at + 0x10) != 0;
    out.frames = file.F32(at + 0x14);
    for (const std::size_t element : Dictionary(file, at + 0x18)) {
        if (element == 0) {
            continue;
        }
        out.elements.emplace_back();
        ParseElement(file, element, textures, out.elements.back());
    }
}

void ParseLight(const File& file, std::size_t at, const std::vector<std::size_t>& luts,
                Scene& scene) {
    if (file.U32(at + 0xB4) == 0) {
        return;
    }
    Light light;
    light.name = file.String(at + 0xC);
    light.position = file.V3(at + 0x48);
    switch (file.U32(at)) {
    case TypeFragmentLight:
        light.type = Light::Type::Fragment;
        light.point = file.U32(at + 0xB8) != 0;
        light.ambient = file.Rgba(at + 0xFC);
        light.diffuse = file.Rgba(at + 0x100);
        light.specular0 = file.Rgba(at + 0x104);
        light.specular1 = file.Rgba(at + 0x108);
        light.direction = file.V3(at + 0x10C);
        if (const std::size_t sampler = file.Ptr(at + 0x118)) {
            ParseLutSampler(file, sampler, luts, light.attenuation);
            light.attenuation_scale = Float20(file.U32(at + 0x128));
            light.attenuation_bias = Float20(file.U32(at + 0x12C));
        }
        break;
    case TypeVertexLight:
        light.type = Light::Type::Vertex;
        light.point = file.U32(at + 0xB8) != 0;
        light.ambient = file.V4(at + 0xBC);
        light.diffuse = file.V4(at + 0xCC);
        light.direction = file.V3(at + 0xDC);
        break;
    case TypeHemisphereLight:
        light.type = Light::Type::Hemisphere;
        light.ambient = file.V4(at + 0xB8);
        light.diffuse = file.V4(at + 0xC8);
        light.direction = file.V3(at + 0xD8);
        light.lerp = file.F32(at + 0xE4);
        break;
    case TypeAmbientLight:
        light.type = Light::Type::Ambient;
        light.ambient = file.Rgba(at + 0xC8);
        break;
    default:
        return;
    }
    scene.lights.push_back(std::move(light));
}

void ParseLightSets(const File& file, std::size_t scene_object, Scene& scene) {
    for (const std::size_t set : PointerList(file, scene_object + 0x20)) {
        LightSet& out = scene.light_sets.emplace_back();
        out.index = file.U32(set);
        for (const std::size_t light : PointerList(file, set + 4)) {
            out.lights.push_back(file.String(light + 4));
        }
    }
}

} // namespace

namespace {

bool IsCgfx(std::span<const std::uint8_t> cgfx) {
    return cgfx.size() >= 0x100 && std::memcmp(cgfx.data(), "CGFX", 4) == 0 &&
           std::memcmp(cgfx.data() + 0x14, "DATA", 4) == 0;
}

} // namespace

std::vector<Texture> ParseCgfxTextures(std::span<const std::uint8_t> cgfx) {
    Scene scene;
    if (IsCgfx(cgfx)) {
        const File file{cgfx};
        TextureTable textures{scene, file, {}};
        for (const std::size_t texture : Dictionary(file, 0x1C + 8)) {
            textures.Resolve(texture);
        }
    }
    return std::move(scene.textures);
}

bool ParseCgfx(std::span<const std::uint8_t> cgfx, Scene& scene) {
    const File file{cgfx};
    if (!IsCgfx(cgfx)) {
        return false;
    }
    enum { Models, Textures, Luts, Lights = 6, Scenes = 8, SkeletalAnims, MaterialAnims };
    const auto table = [](int index) { return std::size_t{0x1C} + index * 8; };

    TextureTable textures{scene, file, {}};
    for (const std::size_t texture : Dictionary(file, table(Textures))) {
        textures.Resolve(texture);
    }
    const auto models = Dictionary(file, table(Models));
    if (models.empty() || models.front() == 0) {
        return false;
    }
    const std::vector<std::size_t> luts = Dictionary(file, table(Luts));
    ParseModel(file, models.front(), luts, textures, scene);
    ParseAnimation(file, table(SkeletalAnims), textures, scene.skeletal);
    ParseAnimation(file, table(MaterialAnims), textures, scene.material);

    for (const std::size_t light : Dictionary(file, table(Lights))) {
        if (light != 0) {
            ParseLight(file, light, luts, scene);
        }
    }
    const std::vector<std::size_t> environments = Dictionary(file, table(Scenes));
    if (!environments.empty() && environments.front() != 0) {
        ParseLightSets(file, environments.front(), scene);
    }
    return !scene.meshes.empty();
}

} // namespace SwitchFrontend::Banner
