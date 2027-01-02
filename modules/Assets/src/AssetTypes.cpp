#include "assets/AssetTypes.hpp"
#include <string_view>

namespace asset
{
std::string_view ToString(TextureSourceFormat format) noexcept
{
    switch (format)
    {
    case TextureSourceFormat::Png:
        return "Png";
    case TextureSourceFormat::Jpeg:
        return "Jpeg";
    case TextureSourceFormat::Ktx2Uastc:
        return "Ktx2Uastc";
    case TextureSourceFormat::Ktx2R16:
        return "Ktx2R16";
    case TextureSourceFormat::Exr:
        return "Exr";
    case TextureSourceFormat::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(TextureColorSpace color_space) noexcept
{
    switch (color_space)
    {
    case TextureColorSpace::Linear:
        return "Linear";
    case TextureColorSpace::Srgb:
        return "Srgb";
    case TextureColorSpace::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(TextureChannelLayout layout) noexcept
{
    switch (layout)
    {
    case TextureChannelLayout::Rgba:
        return "Rgba";
    case TextureChannelLayout::NormalXxxY:
        return "NormalXxxY";
    case TextureChannelLayout::OrdAoRoughDispCavity:
        return "OrdAoRoughDispCavity";
    case TextureChannelLayout::OrmAoRoughMetal:
        return "OrmAoRoughMetal";
    case TextureChannelLayout::FxTranslucencyFuzz:
        return "FxTranslucencyFuzz";
    case TextureChannelLayout::SingleChannel:
        return "SingleChannel";
    case TextureChannelLayout::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(TextureAddressMode mode) noexcept
{
    switch (mode)
    {
    case TextureAddressMode::Wrap:
        return "Wrap";
    case TextureAddressMode::Clamp:
        return "Clamp";
    case TextureAddressMode::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(NormalYConvention convention) noexcept
{
    switch (convention)
    {
    case NormalYConvention::OpenGlPositiveY:
        return "OpenGlPositiveY";
    case NormalYConvention::DirectXNegativeY:
        return "DirectXNegativeY";
    case NormalYConvention::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(MaterialShadingModel model) noexcept
{
    switch (model)
    {
    case MaterialShadingModel::Standard:
        return "Standard";
    case MaterialShadingModel::Foliage:
        return "Foliage";
    case MaterialShadingModel::Unlit:
        return "Unlit";
    case MaterialShadingModel::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(MaterialAlphaMode mode) noexcept
{
    switch (mode)
    {
    case MaterialAlphaMode::Opaque:
        return "Opaque";
    case MaterialAlphaMode::Mask:
        return "Mask";
    case MaterialAlphaMode::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(MaterialSurfacePacking packing) noexcept
{
    switch (packing)
    {
    case MaterialSurfacePacking::Separate:
        return "Separate";
    case MaterialSurfacePacking::MegascansOrd:
        return "MegascansOrd";
    case MaterialSurfacePacking::GltfOrm:
        return "GltfOrm";
    case MaterialSurfacePacking::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(MeshSourceFormat format) noexcept
{
    switch (format)
    {
    case MeshSourceFormat::Fbx:
        return "Fbx";
    case MeshSourceFormat::Obj:
        return "Obj";
    case MeshSourceFormat::MegapackMeshV3:
        return "MegapackMeshV3";
    case MeshSourceFormat::Invalid:
    default:
        return "Invalid";
    }
}

std::string_view ToString(MeshSubObjectLayout layout) noexcept
{
    switch (layout)
    {
    case MeshSubObjectLayout::Single:
        return "Single";
    case MeshSubObjectLayout::Variants:
        return "Variants";
    case MeshSubObjectLayout::Assembly:
        return "Assembly";
    case MeshSubObjectLayout::Invalid:
    default:
        return "Invalid";
    }
}
} // namespace asset
