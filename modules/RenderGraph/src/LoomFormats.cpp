#include "LoomFormats.hpp"
#include "ImageDataFormats.hpp"
#include "ShaderManifestLayout.hpp"
#include <cstdint>
#include <optional>
#include <string_view>

namespace loom
{

namespace
{
    using lodestone::TextureFormat;

    // Depth formats have one meaning each, so the data type that the caller wrote does not matter.
    std::optional<TextureFormat> DepthFormatOf(ImageComponentFormats components)
    {
        switch (components)
        {
        case ImageComponentFormats::D16:
            return TextureFormat::Depth16Unorm;
        case ImageComponentFormats::D24:
            return TextureFormat::Depth24Plus;
        case ImageComponentFormats::D24S8:
            return TextureFormat::Depth24PlusStencil8;
        case ImageComponentFormats::D32:
            return TextureFormat::Depth32Float;
        default:
            break;
        }

        return std::nullopt;
    }

    std::optional<TextureFormat> UnormFormatOf(ImageComponentFormats components)
    {
        switch (components)
        {
        case ImageComponentFormats::R8:
            return TextureFormat::R8Unorm;
        case ImageComponentFormats::RG8:
            return TextureFormat::RG8Unorm;
        case ImageComponentFormats::RGBA8:
            return TextureFormat::RGBA8Unorm;
        case ImageComponentFormats::BGRA8:
            return TextureFormat::BGRA8Unorm;
        // A2B10G10R10 is Vulkan's packed order: red in the low bits, as in TextureFormat's R10G10B10A2
        case ImageComponentFormats::A2B10G10R10:
            return TextureFormat::R10G10B10A2Unorm;
        case ImageComponentFormats::BC7:
            return TextureFormat::BC7RgbaUnorm;
        default:
            break;
        }

        return std::nullopt;
    }

    std::optional<TextureFormat> SrgbFormatOf(ImageComponentFormats components)
    {
        switch (components)
        {
        case ImageComponentFormats::RGBA8:
            return TextureFormat::RGBA8UnormSrgb;
        case ImageComponentFormats::BGRA8:
            return TextureFormat::BGRA8UnormSrgb;
        default:
            break;
        }

        return std::nullopt;
    }

    std::optional<TextureFormat> FloatFormatOf(ImageComponentFormats components)
    {
        switch (components)
        {
        case ImageComponentFormats::R16:
            return TextureFormat::R16Float;
        case ImageComponentFormats::RG16:
            return TextureFormat::RG16Float;
        case ImageComponentFormats::RGBA16:
            return TextureFormat::RGBA16Float;
        case ImageComponentFormats::R32:
            return TextureFormat::R32Float;
        case ImageComponentFormats::RG32:
            return TextureFormat::RG32Float;
        case ImageComponentFormats::RGBA32:
            return TextureFormat::RGBA32Float;
        default:
            break;
        }

        return std::nullopt;
    }

    std::optional<TextureFormat> UintFormatOf(ImageComponentFormats components)
    {
        switch (components)
        {
        case ImageComponentFormats::R32:
            return TextureFormat::R32Uint;
        case ImageComponentFormats::RG32:
            return TextureFormat::RG32Uint;
        case ImageComponentFormats::RGBA32:
            return TextureFormat::RGBA32Uint;
        default:
            break;
        }

        return std::nullopt;
    }

}

std::optional<lodestone::TextureFormat> ToTextureFormat(const ImageFormat& format) noexcept
{
    if (IsMultiPlanarFormat(format))
    {
        return TextureFormat::G8B8R8TwoPlane420Unorm;
    }

    const std::optional<TextureFormat> depth = DepthFormatOf(format.ComponentFormat);
    if (depth.has_value())
    {
        return depth;
    }

    switch (format.DataType)
    {
    case ImageDataType::UNorm:
        return UnormFormatOf(format.ComponentFormat);
    case ImageDataType::sRGB:
        return SrgbFormatOf(format.ComponentFormat);
    case ImageDataType::Float:
        return FloatFormatOf(format.ComponentFormat);
    case ImageDataType::UInt:
        return UintFormatOf(format.ComponentFormat);
    case ImageDataType::SNorm:
        if (format.ComponentFormat == ImageComponentFormats::RGBA8)
        {
            return TextureFormat::RGBA8Snorm;
        }

        break;
    case ImageDataType::UFloat:
        if (format.ComponentFormat == ImageComponentFormats::BC6H)
        {
            return TextureFormat::BC6HRgbUfloat;
        }

        break;
    case ImageDataType::SInt:
        [[fallthrough]];
    case ImageDataType::Invalid:
        break;
    }

    return std::nullopt;
}

std::optional<ImageFormat> ToImageFormat(lodestone::TextureFormat format) noexcept
{
    // every format that ToTextureFormat gives, with the data type that gives it; a depth format takes the type that
    // RhiResources maps to it
    constexpr ImageFormat k_Candidates[]
    {
        ImageFormat{ ImageComponentFormats::D16, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::D24, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::D24S8, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::D32, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::R8, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::RG8, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::BGRA8, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::A2B10G10R10, ImageDataType::UNorm },
        ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::sRGB },
        ImageFormat{ ImageComponentFormats::BGRA8, ImageDataType::sRGB },
        ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::SNorm },
        ImageFormat{ ImageComponentFormats::R16, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::RG16, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::RGBA16, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::R32, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::RG32, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::RGBA32, ImageDataType::Float },
        ImageFormat{ ImageComponentFormats::R32, ImageDataType::UInt },
        ImageFormat{ ImageComponentFormats::RG32, ImageDataType::UInt },
        ImageFormat{ ImageComponentFormats::RGBA32, ImageDataType::UInt },
        ImageFormat{ ImageComponentFormats::G8_B8R8_2Plane420, ImageDataType::UNorm },
        // block-compressed: sampled only, so only an imported image has one
        ImageFormat{ ImageComponentFormats::BC6H, ImageDataType::UFloat },
        ImageFormat{ ImageComponentFormats::BC7, ImageDataType::UNorm },
    };

    for (const ImageFormat& candidate : k_Candidates)
    {
        if (ToTextureFormat(candidate) == format)
        {
            return candidate;
        }
    }

    return std::nullopt;
}

std::string_view TextureFormatName(lodestone::TextureFormat format) noexcept
{
    switch (format)
    {
    case TextureFormat::R8Unorm:
        return "R8Unorm";
    case TextureFormat::RG8Unorm:
        return "RG8Unorm";
    case TextureFormat::RGBA8Unorm:
        return "RGBA8Unorm";
    case TextureFormat::RGBA8UnormSrgb:
        return "RGBA8UnormSrgb";
    case TextureFormat::BGRA8Unorm:
        return "BGRA8Unorm";
    case TextureFormat::BGRA8UnormSrgb:
        return "BGRA8UnormSrgb";
    case TextureFormat::R16Float:
        return "R16Float";
    case TextureFormat::RG16Float:
        return "RG16Float";
    case TextureFormat::RGBA16Float:
        return "RGBA16Float";
    case TextureFormat::R32Float:
        return "R32Float";
    case TextureFormat::RG32Float:
        return "RG32Float";
    case TextureFormat::RGBA32Float:
        return "RGBA32Float";
    case TextureFormat::R32Uint:
        return "R32Uint";
    case TextureFormat::RG32Uint:
        return "RG32Uint";
    case TextureFormat::RGBA32Uint:
        return "RGBA32Uint";
    case TextureFormat::R10G10B10A2Unorm:
        return "R10G10B10A2Unorm";
    case TextureFormat::R11G11B10Ufloat:
        return "R11G11B10Ufloat";
    case TextureFormat::Depth16Unorm:
        return "Depth16Unorm";
    case TextureFormat::Depth24Plus:
        return "Depth24Plus";
    case TextureFormat::Depth24PlusStencil8:
        return "Depth24PlusStencil8";
    case TextureFormat::Depth32Float:
        return "Depth32Float";
    case TextureFormat::RGBA8Snorm:
        return "RGBA8Snorm";
    case TextureFormat::BC6HRgbUfloat:
        return "BC6HRgbUfloat";
    case TextureFormat::BC7RgbaUnorm:
        return "BC7RgbaUnorm";
    case TextureFormat::G8B8R8TwoPlane420Unorm:
        return "G8B8R8TwoPlane420Unorm";
    case TextureFormat::Invalid:
        break;
    }

    return "Invalid";
}

FormatClass FormatClassOf(lodestone::TextureFormat format) noexcept
{
    switch (format)
    {
    case TextureFormat::Depth16Unorm:
        [[fallthrough]];
    case TextureFormat::Depth24Plus:
        [[fallthrough]];
    case TextureFormat::Depth24PlusStencil8:
        [[fallthrough]];
    case TextureFormat::Depth32Float:
        return FormatClass::Depth;
    case TextureFormat::R32Uint:
        [[fallthrough]];
    case TextureFormat::RG32Uint:
        [[fallthrough]];
    case TextureFormat::RGBA32Uint:
        return FormatClass::Uint;
    case TextureFormat::Invalid:
        return FormatClass::Invalid;
    default:
        break;
    }

    return FormatClass::Float;
}

int32_t ComponentCountOf(lodestone::TextureFormat format) noexcept
{
    switch (format)
    {
    case TextureFormat::R8Unorm:
        [[fallthrough]];
    case TextureFormat::R16Float:
        [[fallthrough]];
    case TextureFormat::R32Float:
        [[fallthrough]];
    case TextureFormat::R32Uint:
        [[fallthrough]];
    case TextureFormat::Depth16Unorm:
        [[fallthrough]];
    case TextureFormat::Depth24Plus:
        [[fallthrough]];
    case TextureFormat::Depth24PlusStencil8:
        [[fallthrough]];
    case TextureFormat::Depth32Float:
        return 1;
    case TextureFormat::RG8Unorm:
        [[fallthrough]];
    case TextureFormat::RG16Float:
        [[fallthrough]];
    case TextureFormat::RG32Float:
        [[fallthrough]];
    case TextureFormat::RG32Uint:
        return 2;
    case TextureFormat::R11G11B10Ufloat:
        [[fallthrough]];
    case TextureFormat::BC6HRgbUfloat:
        return 3;
    case TextureFormat::RGBA8Unorm:
        [[fallthrough]];
    case TextureFormat::RGBA8UnormSrgb:
        [[fallthrough]];
    case TextureFormat::BGRA8Unorm:
        [[fallthrough]];
    case TextureFormat::BGRA8UnormSrgb:
        [[fallthrough]];
    case TextureFormat::RGBA16Float:
        [[fallthrough]];
    case TextureFormat::RGBA32Float:
        [[fallthrough]];
    case TextureFormat::RGBA32Uint:
        [[fallthrough]];
    case TextureFormat::R10G10B10A2Unorm:
        [[fallthrough]];
    case TextureFormat::RGBA8Snorm:
        [[fallthrough]];
    case TextureFormat::BC7RgbaUnorm:
        return 4;
    // a shader reads one plane, and each plane has its own format
    case TextureFormat::G8B8R8TwoPlane420Unorm:
        [[fallthrough]];
    case TextureFormat::Invalid:
        break;
    }

    return 0;
}


int32_t PlaneCountOf(lodestone::TextureFormat format) noexcept
{
    if (format == k_NoTextureFormat)
    {
        return 0;
    }

    return format == TextureFormat::G8B8R8TwoPlane420Unorm ? 2 : 1;
}

lodestone::TextureFormat PlaneFormatOf(lodestone::TextureFormat format, int32_t plane) noexcept
{
    if (plane < 0 || plane >= PlaneCountOf(format))
    {
        return k_NoTextureFormat;
    }

    if (format != TextureFormat::G8B8R8TwoPlane420Unorm)
    {
        return format;
    }

    return plane == 0 ? TextureFormat::R8Unorm : TextureFormat::RG8Unorm;
}

int32_t PlaneExtentShiftOf(lodestone::TextureFormat format, int32_t plane) noexcept
{
    return format == TextureFormat::G8B8R8TwoPlane420Unorm && plane == 1 ? 1 : 0;
}

}
