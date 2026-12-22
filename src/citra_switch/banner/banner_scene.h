// SPDX-FileCopyrightText: Azahar Emulator Project
// Copyright(c) 2026: PalindromicBreadLoaf(palindromicbreadloaf@tuta.com)
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace SwitchFrontend::Banner {

using Vec2 = std::array<float, 2>;
using Vec3 = std::array<float, 3>;
using Vec4 = std::array<float, 4>;

struct Matrix {
    std::array<float, 12> m{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
};

Matrix Multiply(const Matrix& a, const Matrix& b);
Matrix Inverse(const Matrix& a);
Matrix Compose(const Vec3& scale, const Vec3& rotation, const Vec3& translation);

struct Texture {
    std::string name;
    std::uint32_t width{};
    std::uint32_t height{};
    std::vector<std::uint8_t> rgba;
};

enum class MapColor {
    Emission,
    Ambient,
    Diffuse,
    Specular0,
    Specular1,
    Constant0,
    Constant5 = Constant0 + 5,
    Count,
};

struct TevStage {
    std::uint32_t sources{};
    std::uint32_t operands{};
    std::uint32_t combine{};
    std::uint32_t scale{};
    std::uint32_t constant{};
};

struct TexCoord {
    std::uint32_t source{};
    std::uint32_t mapping{};
    std::uint32_t transform{};
    Vec2 scale{1, 1};
    float rotation{};
    Vec2 translation{};
};

struct TexMapper {
    int texture{-1};
    std::uint32_t wrap_u{};
    std::uint32_t wrap_v{};
    bool linear{true};
    Vec4 border{};
};

enum LutSlot { LutRefR, LutRefG, LutRefB, LutDist0, LutDist1, LutFresnel, NumLuts };

struct Lut {
    bool present{};
    bool absolute{true};
    std::uint32_t input{};
    float scale{1};
    std::array<float, 256> table{};
};

struct Material {
    std::string name;
    std::uint32_t flags{};
    std::uint32_t translucency{};
    std::array<Vec4, static_cast<int>(MapColor::Count)> colors{};
    std::uint32_t culling{};

    bool depth_test{true};
    bool depth_write{true};
    std::uint32_t depth_func{4};
    std::uint32_t blend_mode{};
    std::uint32_t blend_config{};
    Vec4 blend_color{};

    std::array<TevStage, 6> stages{};
    std::uint32_t buffer_update{};
    Vec4 buffer_color{};
    std::uint32_t alpha_test{};

    std::uint32_t tex_coord_config{};
    std::array<TexCoord, 3> tex_coords{};
    std::array<TexMapper, 3> mappers{};

    std::uint32_t light_set{};
    std::uint32_t fragment_flags{};
    std::uint32_t light_layer{};
    std::uint32_t fresnel_selector{};
    std::uint32_t bump_texture{};
    std::uint32_t bump_mode{};
    bool bump_renormalize{};
    std::array<Lut, NumLuts> luts{};
};

struct Vertex {
    Vec3 position{};
    Vec3 normal{0, 0, 1};
    Vec3 tangent{};
    Vec4 color{1, 1, 1, 1};
    std::array<Vec2, 3> uv{};
    Vec4 bones{};
    Vec4 weights{1, 0, 0, 0};
};

constexpr std::size_t MaxBonesPerSubMesh = 20;

struct SubMesh {
    std::vector<std::uint32_t> bones;
    bool smooth{};
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    Vec3 center{};
};

struct Shape {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    std::vector<SubMesh> sub_meshes;
    bool has_color{};
};

struct Mesh {
    std::uint32_t shape{};
    std::uint32_t material{};
    std::uint32_t priority{};
    bool visible{true};
    std::string node;
};

struct Bone {
    std::string name;
    int parent{-1};
    std::uint32_t billboard{};
    Vec3 scale{1, 1, 1};
    Vec3 rotation{};
    Vec3 translation{};
    Matrix inverse_bind;
};

struct Key {
    float frame{};
    float value{};
    float in_slope{};
    float out_slope{};
};

struct Curve {
    enum class Type { Hermite, Linear, Step };

    std::vector<Key> keys;
    Type type{Type::Hermite};
    std::uint8_t pre_repeat{};
    std::uint8_t post_repeat{};

    bool Exists() const {
        return !keys.empty();
    }
    float Evaluate(float frame) const;
};

enum class ElementType : std::uint32_t {
    Float = 0,
    Boolean = 2,
    Vector2 = 3,
    Vector3 = 4,
    Transform = 5,
    Color = 6,
    Texture = 7,
    QuatTransform = 8,
    MatrixTransform = 9,
};

struct AnimElement {
    std::string name;
    ElementType type{};
    std::array<Curve, 9> curves;
    std::vector<Vec3> scales;
    std::vector<Vec4> rotations;
    std::vector<Vec3> translations;
    std::vector<Matrix> matrices;
    std::vector<int> textures;
    float start_frame{};
};

struct Animation {
    float frames{};
    bool loop{};
    std::vector<AnimElement> elements;
};

struct Light {
    enum class Type { Fragment, Vertex, Hemisphere, Ambient };

    std::string name;
    Type type{};
    bool point{};
    Vec3 position{};
    Vec3 direction{0, 0, -1};
    Vec4 ambient{};
    Vec4 diffuse{};
    Vec4 specular0{};
    Vec4 specular1{};
    float lerp{};

    Lut attenuation;
    float attenuation_scale{};
    float attenuation_bias{};
};

struct LightSet {
    std::uint32_t index{};
    std::vector<std::string> lights;
};

struct Scene {
    std::vector<Texture> textures;
    std::vector<Material> materials;
    std::vector<Shape> shapes;
    std::vector<Mesh> meshes;
    std::vector<Bone> bones;
    Matrix model_transform;
    Animation skeletal;
    Animation material;
    std::vector<Light> lights;
    std::vector<LightSet> light_sets;
};

/// The animated state of a scene at one point in time.
struct Pose {
    Matrix spin;
    Matrix root;
    std::vector<Matrix> bone_world;
    std::vector<Material> materials;
    std::vector<std::uint32_t> draw_order;
};

float AnimationFrame(const Animation& animation, float frame);
void Evaluate(const Scene& scene, float frame, float spin, const Matrix& view, Pose& pose);

} // namespace SwitchFrontend::Banner
