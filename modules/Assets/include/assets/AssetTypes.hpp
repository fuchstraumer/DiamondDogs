#pragma once
#ifndef DIAMOND_DOGS_ASSETS_ASSET_TYPES_HPP
#define DIAMOND_DOGS_ASSETS_ASSET_TYPES_HPP
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/MathReflect.hpp"
#include "verity/VerityRefs.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace asset
{
/** @brief Encoding of the immutable source blob owned by an asset::Texture2D. */
enum class TextureSourceFormat : uint8_t
{
    Invalid = 0,
    Png = 1,
    Jpeg = 2,
    Ktx2Uastc = 3,
    Ktx2R16 = 4,
    Exr = 5,
    Ktx2R16BytePlanes = 6,
};

/** @brief Transfer function of an asset::Texture2D source payload. */
enum class TextureColorSpace : uint8_t
{
    Invalid = 0,
    Linear = 1,
    Srgb = 2,
};

/** @brief Standard semantic channel names for asset::TextureChannels. Custom names are allowed. */
namespace channel
{
inline constexpr std::string_view BaseColorR{ "BaseColor.R" };
inline constexpr std::string_view BaseColorG{ "BaseColor.G" };
inline constexpr std::string_view BaseColorB{ "BaseColor.B" };
inline constexpr std::string_view Opacity{ "Opacity" };
inline constexpr std::string_view NormalX{ "Normal.X" };
inline constexpr std::string_view NormalY{ "Normal.Y" };
inline constexpr std::string_view NormalZ{ "Normal.Z" };
inline constexpr std::string_view Ao{ "AO" };
inline constexpr std::string_view Roughness{ "Roughness" };
inline constexpr std::string_view Metalness{ "Metalness" };
inline constexpr std::string_view Displacement{ "Displacement" };
inline constexpr std::string_view Cavity{ "Cavity" };
inline constexpr std::string_view Translucency{ "Translucency" };
inline constexpr std::string_view Fuzz{ "Fuzz" };
inline constexpr std::string_view Transmission{ "Transmission" };
inline constexpr std::string_view EmissiveR{ "Emissive.R" };
inline constexpr std::string_view EmissiveG{ "Emissive.G" };
inline constexpr std::string_view EmissiveB{ "Emissive.B" };
} // namespace channel

/** @brief Semantic channel names for the R, G, B, and A lanes of an asset::Texture2D. Empty means unused. */
struct TextureChannels
{
    std::string R;
    std::string G;
    std::string B;
    std::string A;

    friend bool operator==(const TextureChannels&, const TextureChannels&) noexcept = default;
};

/** @brief Mipmap and sampler wrap policy for an asset::Texture2D. */
enum class TextureAddressMode : uint8_t
{
    Invalid = 0,
    Wrap = 1,
    Clamp = 2,
};

/** @brief Tangent-space green-channel convention for normal maps. */
enum class NormalYConvention : uint8_t
{
    Invalid = 0,
    OpenGlPositiveY = 1,
    DirectXNegativeY = 2,
};

/** @brief Authored 2D texture asset referencing an immutable source image or pre-packed KTX2 blob. */
struct Texture2D
{
    vy::BlobRef SourceBlob{};
    TextureSourceFormat SourceFormat{ TextureSourceFormat::Png };
    TextureColorSpace ColorSpace{ TextureColorSpace::Srgb };
    TextureChannels Channels
    {
        std::string{ channel::BaseColorR },
        std::string{ channel::BaseColorG },
        std::string{ channel::BaseColorB },
        {},
    };
    TextureAddressMode AddressMode{ TextureAddressMode::Wrap };
    NormalYConvention NormalY{ NormalYConvention::OpenGlPositiveY };
    int32_t MaxResolution{ 4096 };
    bool GenerateMips{ true };
    bool PreserveAlphaCoverage{ false };
    float HeightMin{ 0.0f };
    float HeightMax{ 1.0f };

    friend bool operator==(const Texture2D&, const Texture2D&) noexcept = default;
};

/** @brief Deferred lighting class selected by an asset::Material. */
enum class MaterialShadingModel : uint8_t
{
    Invalid = 0,
    Standard = 1,
    Foliage = 2,
    Unlit = 3,
};

/** @brief Surface opacity handling for an asset::Material. */
enum class MaterialAlphaMode : uint8_t
{
    Invalid = 0,
    Opaque = 1,
    Mask = 2,
};

/** @brief Describes how AO, roughness, metalness, and displacement maps are supplied on an asset::Material. */
enum class MaterialSurfacePacking : uint8_t
{
    Invalid = 0,
    Separate = 1,
    MegascansOrd = 2,
    GltfOrm = 3,
};

/** @brief Authored PBR material asset. Supports Verity prototypes to form material instance chains. */
struct Material
{
    MaterialShadingModel ShadingModel{ MaterialShadingModel::Standard };
    MaterialAlphaMode AlphaMode{ MaterialAlphaMode::Opaque };
    MaterialSurfacePacking SurfacePacking{ MaterialSurfacePacking::Separate };
    float AlphaCutoff{ 0.5f };
    bool DoubleSided{ false };

    math::Float3 BaseColorFactor{ 1.0f, 1.0f, 1.0f };
    float Opacity{ 1.0f };
    float RoughnessFactor{ 0.5f };
    float MetalnessFactor{ 0.0f };
    float AoStrength{ 1.0f };
    float NormalStrength{ 1.0f };
    float CavityStrength{ 1.0f };
    math::Float3 EmissiveColor{ 0.0f, 0.0f, 0.0f };
    float EmissiveIntensity{ 0.0f };
    math::Float2 UvScale{ 1.0f, 1.0f };
    math::Float2 UvOffset{ 0.0f, 0.0f };

    vy::Ref<Texture2D> BaseColorMap{};
    vy::Ref<Texture2D> NormalMap{};
    vy::Ref<Texture2D> SurfaceMap{};
    vy::Ref<Texture2D> RoughnessMap{};
    vy::Ref<Texture2D> MetalnessMap{};
    vy::Ref<Texture2D> AoMap{};
    vy::Ref<Texture2D> EmissiveMap{};
    vy::Ref<Texture2D> FxMap{};
    vy::Ref<Texture2D> HeightMap{};

    friend bool operator==(const Material&, const Material&) noexcept = default;
};

/** @brief File format of the immutable source mesh blob owned by an asset::StaticMesh. */
enum class MeshSourceFormat : uint8_t
{
    Invalid = 0,
    Fbx = 1,
    Obj = 2,
    MegapackMeshV3 = 3,
};

/** @brief Hint describing how sub-nodes in a source mesh are arranged. */
enum class MeshSubObjectLayout : uint8_t
{
    Invalid = 0,
    Single = 1,
    Variants = 2,
    Assembly = 3,
};

/** @brief Maps one named material slot of an asset::StaticMesh to its default asset::Material. */
struct StaticMeshSlot
{
    std::string SlotName;
    vy::Ref<Material> DefaultMaterial{};

    friend bool operator==(const StaticMeshSlot&, const StaticMeshSlot&) noexcept = default;
};

/** @brief Authored static mesh asset referencing a source mesh blob, cook policy, and default materials. */
struct StaticMesh
{
    vy::BlobRef SourceBlob{};
    MeshSourceFormat SourceFormat{ MeshSourceFormat::Fbx };
    MeshSubObjectLayout SubObjectLayout{ MeshSubObjectLayout::Single };
    std::string SourceNodeFilter;
    float UnitScaleMeters{ 1.0f };
    bool GenerateTangents{ true };
    bool BuildClusters{ true };
    int32_t MaxClusterTriangles{ 124 };
    float DebrisRelativeSize{ 0.001f };
    std::vector<StaticMeshSlot> MaterialSlots;

    friend bool operator==(const StaticMesh&, const StaticMesh&) noexcept = default;
};
} // namespace asset

template<>
struct foundation::reflect::Describe<asset::TextureSourceFormat>
{
    using T = asset::TextureSourceFormat;

    static constexpr std::string_view Name{ "asset.TextureSourceFormat" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset source format." },
        EnumCase<T>{ "Png", T::Png, "8-bit or 16-bit PNG image." },
        EnumCase<T>{ "Jpeg", T::Jpeg, "8-bit JPEG image." },
        EnumCase<T>{ "Ktx2Uastc", T::Ktx2Uastc, "Pre-packed Basis Universal UASTC KTX2." },
        EnumCase<T>{ "Ktx2R16", T::Ktx2R16, "Pre-packed linear R16_UNORM KTX2 height map." },
        EnumCase<T>{ "Exr", T::Exr, "OpenEXR high dynamic range image." },
        EnumCase<T>{ "Ktx2R16BytePlanes", T::Ktx2R16BytePlanes, "Pre-packed linear R16_UNORM KTX2 height map stored as high-byte then low-byte planes per mip." },
    };
};

template<>
struct foundation::reflect::Describe<asset::TextureColorSpace>
{
    using T = asset::TextureColorSpace;

    static constexpr std::string_view Name{ "asset.TextureColorSpace" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset color space." },
        EnumCase<T>{ "Linear", T::Linear, "Linear numeric data." },
        EnumCase<T>{ "Srgb", T::Srgb, "sRGB encoded color." },
    };
};

template<>
struct foundation::reflect::Describe<asset::TextureChannels>
{
    using T = asset::TextureChannels;

    static constexpr std::string_view Name{ "asset.TextureChannels" };
    static constexpr std::string_view Doc{ "Semantic channel names for R, G, B, and A; empty means unused." };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "R", &T::R },
        Field<T, std::string>{ "G", &T::G },
        Field<T, std::string>{ "B", &T::B },
        Field<T, std::string>{ "A", &T::A },
    };
};

template<>
struct foundation::reflect::Describe<asset::TextureAddressMode>
{
    using T = asset::TextureAddressMode;

    static constexpr std::string_view Name{ "asset.TextureAddressMode" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset addressing mode." },
        EnumCase<T>{ "Wrap", T::Wrap, "Tiling wrap addressing." },
        EnumCase<T>{ "Clamp", T::Clamp, "Clamp-to-edge addressing." },
    };
};

template<>
struct foundation::reflect::Describe<asset::NormalYConvention>
{
    using T = asset::NormalYConvention;

    static constexpr std::string_view Name{ "asset.NormalYConvention" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset normal convention." },
        EnumCase<T>{ "OpenGlPositiveY", T::OpenGlPositiveY, "OpenGL (+Y up) tangent-space normal." },
        EnumCase<T>{ "DirectXNegativeY", T::DirectXNegativeY, "DirectX (-Y down) tangent-space normal." },
    };
};

template<>
struct foundation::reflect::Describe<asset::Texture2D>
{
    using T = asset::Texture2D;

    static constexpr std::string_view Name{ "asset.Texture2D" };
    static constexpr std::string_view Doc{ "Authored 2D texture referencing a source blob and color/channel metadata." };
    static constexpr std::tuple Fields
    {
        Field<T, vy::BlobRef>{ "SourceBlob", &T::SourceBlob, { .Doc = "Immutable source image or KTX2 blob." } },
        Field<T, asset::TextureSourceFormat>{ "SourceFormat", &T::SourceFormat },
        Field<T, asset::TextureColorSpace>{ "ColorSpace", &T::ColorSpace },
        Field<T, asset::TextureChannels>{ "Channels", &T::Channels },
        Field<T, asset::TextureAddressMode>{ "AddressMode", &T::AddressMode },
        Field<T, asset::NormalYConvention>{ "NormalY", &T::NormalY },
        Field<T, int32_t>
        {
            "MaxResolution",
            &T::MaxResolution,
            { .Unit = "px", .Range = FieldRange{ 16.0, 4096.0 }, .Doc = "Maximum cooked edge size in texels." },
        },
        Field<T, bool>{ "GenerateMips", &T::GenerateMips },
        Field<T, bool>{ "PreserveAlphaCoverage", &T::PreserveAlphaCoverage },
        Field<T, float>{ "HeightMin", &T::HeightMin, { .Doc = "Lower displacement bound for height maps." } },
        Field<T, float>{ "HeightMax", &T::HeightMax, { .Doc = "Upper displacement bound for height maps." } },
    };
};

template<>
struct foundation::reflect::Describe<asset::MaterialShadingModel>
{
    using T = asset::MaterialShadingModel;

    static constexpr std::string_view Name{ "asset.MaterialShadingModel" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset shading model." },
        EnumCase<T>{ "Standard", T::Standard, "Opaque or masked GGX metallic-roughness surface." },
        EnumCase<T>{ "Foliage", T::Foliage, "Two-sided foliage with translucency." },
        EnumCase<T>{ "Unlit", T::Unlit, "Emissive or unlit surface." },
    };
};

template<>
struct foundation::reflect::Describe<asset::MaterialAlphaMode>
{
    using T = asset::MaterialAlphaMode;

    static constexpr std::string_view Name{ "asset.MaterialAlphaMode" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset alpha mode." },
        EnumCase<T>{ "Opaque", T::Opaque, "Fully opaque surface." },
        EnumCase<T>{ "Mask", T::Mask, "Alpha-tested cutout using AlphaCutoff." },
    };
};

template<>
struct foundation::reflect::Describe<asset::MaterialSurfacePacking>
{
    using T = asset::MaterialSurfacePacking;

    static constexpr std::string_view Name{ "asset.MaterialSurfacePacking" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset surface map packing." },
        EnumCase<T>{ "Separate", T::Separate, "Separate RoughnessMap, MetalnessMap, and AoMap refs." },
        EnumCase<T>{ "MegascansOrd", T::MegascansOrd, "SurfaceMap packs AO, Roughness, Displacement, Cavity." },
        EnumCase<T>{ "GltfOrm", T::GltfOrm, "SurfaceMap packs AO, Roughness, Metalness." },
    };
};

template<>
struct foundation::reflect::Describe<asset::Material>
{
    using T = asset::Material;

    static constexpr std::string_view Name{ "asset.Material" };
    static constexpr std::string_view Doc{ "Authored PBR material; supports Verity prototypes for material instances." };
    static constexpr std::tuple Fields
    {
        Field<T, asset::MaterialShadingModel>{ "ShadingModel", &T::ShadingModel },
        Field<T, asset::MaterialAlphaMode>{ "AlphaMode", &T::AlphaMode },
        Field<T, asset::MaterialSurfacePacking>{ "SurfacePacking", &T::SurfacePacking },
        Field<T, float>{ "AlphaCutoff", &T::AlphaCutoff, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, bool>{ "DoubleSided", &T::DoubleSided },
        Field<T, math::Float3>
        {
            "BaseColorFactor",
            &T::BaseColorFactor,
            { .Doc = "Linear RGB base color multiplier in [0, 1].", .Ui = { .Widget = "ColorRgb" } },
        },
        Field<T, float>{ "Opacity", &T::Opacity, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "RoughnessFactor", &T::RoughnessFactor, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "MetalnessFactor", &T::MetalnessFactor, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "AoStrength", &T::AoStrength, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "NormalStrength", &T::NormalStrength, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "CavityStrength", &T::CavityStrength, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, math::Float3>
        {
            "EmissiveColor",
            &T::EmissiveColor,
            { .Doc = "Linear RGB emissive color in [0, 1].", .Ui = { .Widget = "ColorRgb" } },
        },
        Field<T, float>{ "EmissiveIntensity", &T::EmissiveIntensity, { .Range = FieldRange{ 0.0, 10000.0 } } },
        Field<T, math::Float2>{ "UvScale", &T::UvScale },
        Field<T, math::Float2>{ "UvOffset", &T::UvOffset },
        Field<T, vy::Ref<asset::Texture2D>>{ "BaseColorMap", &T::BaseColorMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "NormalMap", &T::NormalMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "SurfaceMap", &T::SurfaceMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "RoughnessMap", &T::RoughnessMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "MetalnessMap", &T::MetalnessMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "AoMap", &T::AoMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "EmissiveMap", &T::EmissiveMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "FxMap", &T::FxMap },
        Field<T, vy::Ref<asset::Texture2D>>{ "HeightMap", &T::HeightMap },
    };
};

template<>
struct foundation::reflect::Describe<asset::MeshSourceFormat>
{
    using T = asset::MeshSourceFormat;

    static constexpr std::string_view Name{ "asset.MeshSourceFormat" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset mesh source format." },
        EnumCase<T>{ "Fbx", T::Fbx, "Autodesk FBX mesh or scene file." },
        EnumCase<T>{ "Obj", T::Obj, "Wavefront OBJ mesh file." },
        EnumCase<T>{ "MegapackMeshV3", T::MegapackMeshV3, "Pre-clustered megapack .mesh v3 file." },
    };
};

template<>
struct foundation::reflect::Describe<asset::MeshSubObjectLayout>
{
    using T = asset::MeshSubObjectLayout;

    static constexpr std::string_view Name{ "asset.MeshSubObjectLayout" };
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid, "Unset sub-object layout." },
        EnumCase<T>{ "Single", T::Single, "Single cohesive static mesh." },
        EnumCase<T>{ "Variants", T::Variants, "Multiple mesh variants centered near the origin." },
        EnumCase<T>{ "Assembly", T::Assembly, "Multiple positioned sub-parts forming one assembly." },
    };
};

template<>
struct foundation::reflect::Describe<asset::StaticMeshSlot>
{
    using T = asset::StaticMeshSlot;

    static constexpr std::string_view Name{ "asset.StaticMeshSlot" };
    static constexpr std::string_view Doc{ "Material slot name and default Material reference on a StaticMesh." };
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "SlotName", &T::SlotName },
        Field<T, vy::Ref<asset::Material>>{ "DefaultMaterial", &T::DefaultMaterial },
    };
};

template<>
struct foundation::reflect::Describe<asset::StaticMesh>
{
    using T = asset::StaticMesh;

    static constexpr std::string_view Name{ "asset.StaticMesh" };
    static constexpr std::string_view Doc{ "Authored static mesh asset referencing source geometry and default materials." };
    static constexpr std::tuple Fields
    {
        Field<T, vy::BlobRef>{ "SourceBlob", &T::SourceBlob, { .Doc = "Immutable source mesh blob." } },
        Field<T, asset::MeshSourceFormat>{ "SourceFormat", &T::SourceFormat },
        Field<T, asset::MeshSubObjectLayout>{ "SubObjectLayout", &T::SubObjectLayout },
        Field<T, std::string>{ "SourceNodeFilter", &T::SourceNodeFilter },
        Field<T, float>
        {
            "UnitScaleMeters",
            &T::UnitScaleMeters,
            { .Unit = "m", .Range = FieldRange{ 1.0e-4, 1.0e4 }, .Doc = "Scale multiplier to convert source units to metres." },
        },
        Field<T, bool>{ "GenerateTangents", &T::GenerateTangents },
        Field<T, bool>{ "BuildClusters", &T::BuildClusters },
        Field<T, int32_t>
        {
            "MaxClusterTriangles",
            &T::MaxClusterTriangles,
            { .Range = FieldRange{ 16.0, 124.0 }, .Doc = "Maximum triangles per meshlet cluster." },
        },
        Field<T, float>
        {
            "DebrisRelativeSize",
            &T::DebrisRelativeSize,
            { .Range = FieldRange{ 0.0, 0.25 }, .Doc = "Prune disconnected pieces smaller than this fraction of bounds." },
        },
        Field<T, std::vector<asset::StaticMeshSlot>>{ "MaterialSlots", &T::MaterialSlots },
    };
};

#endif // !DIAMOND_DOGS_ASSETS_ASSET_TYPES_HPP
