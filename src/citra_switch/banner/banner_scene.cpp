// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cmath>
#include <string_view>
#include <tuple>

#include "citra_switch/banner/banner_scene.h"

namespace SwitchFrontend::Banner {

namespace {

Vec3 Normalize(const Vec3& v) {
    const float length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (length < 1e-6f) {
        return {0, 0, 0};
    }
    return {v[0] / length, v[1] / length, v[2] / length};
}

Matrix FromQuaternion(const Vec4& q) {
    const auto [x, y, z, w] = q;
    return Matrix{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 0,
                   2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 0,
                   2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), 0}};
}

Matrix AnimatedLocal(const Bone& bone, const AnimElement* element, float frame) {
    Vec3 scale = bone.scale;
    Vec3 rotation = bone.rotation;
    Vec3 translation = bone.translation;

    if (!element) {
        return Compose(scale, rotation, translation);
    }

    const auto index = [&](std::size_t size) {
        const float local = std::max(0.0f, frame - element->start_frame);
        return std::min(static_cast<std::size_t>(local), size - 1);
    };

    switch (element->type) {
    case ElementType::Transform:
        for (int i = 0; i < 3; ++i) {
            if (element->curves[i].Exists()) {
                scale[i] = element->curves[i].Evaluate(frame);
            }
            if (element->curves[3 + i].Exists()) {
                rotation[i] = element->curves[3 + i].Evaluate(frame);
            }
            if (element->curves[6 + i].Exists()) {
                translation[i] = element->curves[6 + i].Evaluate(frame);
            }
        }
        break;
    case ElementType::MatrixTransform:
        if (!element->matrices.empty()) {
            return element->matrices[index(element->matrices.size())];
        }
        break;
    case ElementType::QuatTransform: {
        if (!element->scales.empty()) {
            scale = element->scales[index(element->scales.size())];
        }
        if (!element->translations.empty()) {
            translation = element->translations[index(element->translations.size())];
        }
        Matrix out = element->rotations.empty()
                         ? Compose({1, 1, 1}, rotation, {0, 0, 0})
                         : FromQuaternion(element->rotations[index(element->rotations.size())]);
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                out.m[row * 4 + column] *= scale[column];
            }
            out.m[row * 4 + 3] = translation[row];
        }
        return out;
    }
    default:
        break;
    }
    return Compose(scale, rotation, translation);
}

Vec3 Cross(const Vec3& a, const Vec3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

enum BillboardMode : std::uint32_t {
    World = 1,
    WorldViewpoint,
    Screen,
    ScreenViewpoint,
    YAxial,
    YAxialViewpoint,
};

void Billboard(Matrix& world, const Matrix& local, std::uint32_t mode, const Matrix& view) {
    Matrix in_view = Multiply(view, world);

    std::array<float, 3> scale;
    for (int c = 0; c < 3; ++c) {
        scale[c] = std::sqrt(in_view.m[c] * in_view.m[c] + in_view.m[4 + c] * in_view.m[4 + c] +
                             in_view.m[8 + c] * in_view.m[8 + c]);
    }

    const bool viewpoint =
        mode == WorldViewpoint || mode == ScreenViewpoint || mode == YAxialViewpoint;
    Vec3 z{0, 0, 1};
    if (viewpoint) {
        z = Normalize({-in_view.m[3], -in_view.m[7], -in_view.m[11]});
    }
    Vec3 y;
    if (mode == Screen || mode == ScreenViewpoint) {
        const float roll = std::atan2(local.m[4], local.m[0]);
        y = {-std::sin(roll), std::cos(roll), 0};
    } else {
        y = Normalize({in_view.m[1], in_view.m[5], in_view.m[9]});
    }
    const Vec3 x = Normalize(Cross(y, z));
    if (mode == YAxial || mode == YAxialViewpoint) {
        z = Cross(x, y);
    } else {
        y = Cross(z, x);
    }
    for (int row = 0; row < 3; ++row) {
        in_view.m[row * 4 + 0] = x[row] * scale[0];
        in_view.m[row * 4 + 1] = y[row] * scale[1];
        in_view.m[row * 4 + 2] = z[row] * scale[2];
    }
    world = Multiply(Inverse(view), in_view);
}

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}

// Splits `Materials["name"].Property` into its two halves.
bool SplitTarget(std::string_view target, std::string_view& name, std::string_view& property) {
    constexpr std::string_view prefix = "Materials[\"";
    if (!StartsWith(target, prefix)) {
        return false;
    }
    const auto end = target.find("\"].", prefix.size());
    if (end == std::string_view::npos) {
        return false;
    }
    name = target.substr(prefix.size(), end - prefix.size());
    property = target.substr(end + 3);
    return true;
}

void ApplyMaterialElement(Material& material, std::string_view property, const AnimElement& element,
                          float frame) {
    const auto apply = [&](float& value, int curve) {
        if (element.curves[curve].Exists()) {
            value = element.curves[curve].Evaluate(frame);
        }
    };

    if (StartsWith(property, "MaterialColor.")) {
        static constexpr std::array<std::string_view, static_cast<int>(MapColor::Count)> names{
            "Emission",  "Ambient",   "Diffuse",   "Specular0", "Specular1", "Constant0",
            "Constant1", "Constant2", "Constant3", "Constant4", "Constant5"};
        const auto field = property.substr(14);
        for (std::size_t i = 0; i < names.size(); ++i) {
            if (field == names[i]) {
                for (int c = 0; c < 4; ++c) {
                    apply(material.colors[i][c], c);
                }
            }
        }
        return;
    }

    const auto indexed = [&](std::string_view prefix, std::size_t& index) {
        if (!StartsWith(property, prefix) || property.size() <= prefix.size() + 2) {
            return false;
        }
        index = static_cast<std::size_t>(property[prefix.size()] - '0');
        property = property.substr(prefix.size() + 3);
        return index < 3;
    };

    std::size_t index = 0;
    if (indexed("TextureCoordinators[", index)) {
        TexCoord& coord = material.tex_coords[index];
        if (property == "Scale") {
            apply(coord.scale[0], 0);
            apply(coord.scale[1], 1);
        } else if (property == "Translate") {
            apply(coord.translation[0], 0);
            apply(coord.translation[1], 1);
        } else if (property == "Rotate") {
            apply(coord.rotation, 0);
        }
    } else if (indexed("TextureMappers[", index)) {
        TexMapper& mapper = material.mappers[index];
        if (property == "Sampler.BorderColor") {
            for (int c = 0; c < 4; ++c) {
                apply(mapper.border[c], c);
            }
        } else if (element.type == ElementType::Texture && element.curves[0].Exists() &&
                   !element.textures.empty()) {
            const float picked = element.curves[0].Evaluate(frame);
            const auto entry = static_cast<std::size_t>(std::clamp(picked, 0.0f, 4096.0f) + 0.5f);
            mapper.texture = element.textures[std::min(entry, element.textures.size() - 1)];
        }
    }
}

void SortMeshes(const Scene& scene, const Matrix& view, Pose& pose) {
    struct Entry {
        std::uint32_t layer;
        std::uint32_t priority;
        float depth;
        std::uint32_t mesh;
    };
    std::vector<Entry> entries;
    for (std::uint32_t i = 0; i < scene.meshes.size(); ++i) {
        const Mesh& mesh = scene.meshes[i];
        const Shape& shape = scene.shapes[mesh.shape];
        if (!mesh.visible || shape.sub_meshes.empty()) {
            continue;
        }
        const std::uint32_t layer = pose.materials[mesh.material].translucency;
        float depth = 0;
        if (layer != 0) {
            const SubMesh& sub = shape.sub_meshes.front();
            Matrix world = pose.root;
            if (!sub.bones.empty() && sub.bones[0] < pose.bone_world.size()) {
                world = pose.bone_world[sub.bones[0]];
                if (sub.smooth) {
                    world = Multiply(world, scene.bones[sub.bones[0]].inverse_bind);
                }
            }
            const Matrix model_view = Multiply(view, world);
            depth = model_view.m[8] * sub.center[0] + model_view.m[9] * sub.center[1] +
                    model_view.m[10] * sub.center[2] + model_view.m[11];
        }
        entries.push_back({layer, mesh.priority, depth, i});
    }
    std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        return std::tie(a.layer, a.priority, a.depth) < std::tie(b.layer, b.priority, b.depth);
    });
    pose.draw_order.clear();
    for (const Entry& entry : entries) {
        pose.draw_order.push_back(entry.mesh);
    }
}

} // namespace

Matrix Multiply(const Matrix& a, const Matrix& b) {
    Matrix out;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) {
            float value = column == 3 ? a.m[row * 4 + 3] : 0.0f;
            for (int k = 0; k < 3; ++k) {
                value += a.m[row * 4 + k] * b.m[k * 4 + column];
            }
            out.m[row * 4 + column] = value;
        }
    }
    return out;
}

Matrix Inverse(const Matrix& a) {
    const auto& m = a.m;
    const float c00 = m[5] * m[10] - m[6] * m[9];
    const float c01 = m[6] * m[8] - m[4] * m[10];
    const float c02 = m[4] * m[9] - m[5] * m[8];
    const float det = m[0] * c00 + m[1] * c01 + m[2] * c02;
    if (std::abs(det) < 1e-12f) {
        return {};
    }
    const float inv = 1.0f / det;
    Matrix out{{c00 * inv, (m[2] * m[9] - m[1] * m[10]) * inv, (m[1] * m[6] - m[2] * m[5]) * inv, 0,
                c01 * inv, (m[0] * m[10] - m[2] * m[8]) * inv, (m[2] * m[4] - m[0] * m[6]) * inv, 0,
                c02 * inv, (m[1] * m[8] - m[0] * m[9]) * inv, (m[0] * m[5] - m[1] * m[4]) * inv,
                0}};
    for (int row = 0; row < 3; ++row) {
        out.m[row * 4 + 3] =
            -(out.m[row * 4] * m[3] + out.m[row * 4 + 1] * m[7] + out.m[row * 4 + 2] * m[11]);
    }
    return out;
}

Matrix Compose(const Vec3& scale, const Vec3& rotation, const Vec3& translation) {
    const float cx = std::cos(rotation[0]), sx = std::sin(rotation[0]);
    const float cy = std::cos(rotation[1]), sy = std::sin(rotation[1]);
    const float cz = std::cos(rotation[2]), sz = std::sin(rotation[2]);
    return Matrix{{cz * cy * scale[0], (cz * sy * sx - sz * cx) * scale[1],
                   (cz * sy * cx + sz * sx) * scale[2], translation[0], sz * cy * scale[0],
                   (sz * sy * sx + cz * cx) * scale[1], (sz * sy * cx - cz * sx) * scale[2],
                   translation[1], -sy * scale[0], cy * sx * scale[1], cy * cx * scale[2],
                   translation[2]}};
}

float Curve::Evaluate(float frame) const {
    if (keys.empty()) {
        return 0;
    }
    const float first = keys.front().frame;
    const float last = keys.back().frame;
    const float span = last - first;
    const std::uint8_t repeat = frame < first ? pre_repeat : post_repeat;
    float offset = 0;
    if (span > 0 && (frame < first || frame > last) && repeat != 0) {
        const float cycles = std::floor((frame - first) / span);
        float local = frame - first - cycles * span;
        if (repeat == 2 && std::fmod(std::abs(cycles), 2.0f) >= 1.0f) {
            local = span - local;
        } else if (repeat == 3) {
            offset = cycles * (keys.back().value - keys.front().value);
        }
        frame = first + local;
    }
    if (frame <= first) {
        return keys.front().value + offset;
    }
    if (frame >= last) {
        return keys.back().value + offset;
    }

    const auto next = std::upper_bound(keys.begin(), keys.end(), frame,
                                       [](float f, const Key& key) { return f < key.frame; });
    const Key& a = *(next - 1);
    const Key& b = *next;
    const float length = b.frame - a.frame;
    if (type == Type::Step || length <= 0) {
        return a.value + offset;
    }
    const float t = (frame - a.frame) / length;
    if (type == Type::Linear) {
        return a.value + (b.value - a.value) * t + offset;
    }
    const float t2 = t * t;
    const float t3 = t2 * t;
    return a.value * (2 * t3 - 3 * t2 + 1) + b.value * (-2 * t3 + 3 * t2) +
           a.out_slope * length * (t3 - 2 * t2 + t) + b.in_slope * length * (t3 - t2) + offset;
}

float AnimationFrame(const Animation& animation, float frame) {
    if (animation.frames <= 0) {
        return 0;
    }
    return animation.loop ? std::fmod(frame, animation.frames) : std::min(frame, animation.frames);
}

void Evaluate(const Scene& scene, float frame, float spin, const Matrix& view, Pose& pose) {
    pose.spin = Compose({1, 1, 1}, {0, spin, 0}, {0, 0, 0});
    pose.root = Multiply(pose.spin, scene.model_transform);
    const float skeletal_frame = AnimationFrame(scene.skeletal, frame);
    pose.bone_world.assign(scene.bones.size(), pose.root);
    std::vector<Matrix> locals(scene.bones.size());
    for (std::size_t i = 0; i < scene.bones.size(); ++i) {
        const Bone& bone = scene.bones[i];
        const AnimElement* element = nullptr;
        for (const AnimElement& candidate : scene.skeletal.elements) {
            if (candidate.name == bone.name) {
                element = &candidate;
                break;
            }
        }
        const Matrix& parent = bone.parent >= 0 && static_cast<std::size_t>(bone.parent) < i
                                   ? pose.bone_world[bone.parent]
                                   : pose.root;
        const Matrix local = AnimatedLocal(bone, element, skeletal_frame);
        pose.bone_world[i] = Multiply(parent, local);
        locals[i] = local;
    }

    for (std::size_t i = 0; i < scene.bones.size(); ++i) {
        if (scene.bones[i].billboard != 0) {
            Billboard(pose.bone_world[i], locals[i], scene.bones[i].billboard, view);
        }
    }

    const float material_frame = AnimationFrame(scene.material, frame);
    pose.materials = scene.materials;
    for (const AnimElement& element : scene.material.elements) {
        std::string_view name;
        std::string_view property;
        if (!SplitTarget(element.name, name, property)) {
            continue;
        }
        for (Material& material : pose.materials) {
            if (material.name == name) {
                ApplyMaterialElement(material, property, element, material_frame);
            }
        }
    }
    SortMeshes(scene, view, pose);
}

} // namespace SwitchFrontend::Banner
