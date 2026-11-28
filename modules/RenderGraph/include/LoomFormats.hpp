#pragma once
#ifndef DIAMOND_DOGS_LOOM_FORMATS_HPP
#define DIAMOND_DOGS_LOOM_FORMATS_HPP
#include <cstdint>
#include <optional>
#include <string_view>

// Loom declares image formats in Lodestone's vocabulary (TextureFormat), because reflection reports a storage image's
// format in it: the check is then ==. The enum is declared opaque here, so the header stays light; code that names an
// enumerator includes Lodestone's ResourceFlags.hpp.
namespace lodestone
{
    enum class TextureFormat : uint8_t;
}

struct ImageFormat;

namespace loom
{
    // The value 0 of TextureFormat: no format.
    inline constexpr lodestone::TextureFormat k_NoTextureFormat{};

    // NV12 (foundation's G8_B8R8_2Plane420): an R8 luma plane, and an RG8 chroma plane at half the width and height.
    // Stub for a Lodestone request: Lodestone's TextureFormat has no multi-planar format yet, so Loom uses a value
    // that Lodestone's enum does not name. No shader binds it: a shader binds a plane, through a view.
    inline constexpr lodestone::TextureFormat k_Nv12Format{ 0xF0 };

    // The planes of a format: 2 for NV12, 1 for every other format, 0 for no format.
    [[nodiscard]] int32_t PlaneCountOf(lodestone::TextureFormat format) noexcept;

    // The format of one plane: a single-plane format is its own plane 0. No format for a plane the format lacks.
    [[nodiscard]] lodestone::TextureFormat PlaneFormatOf(lodestone::TextureFormat format, int32_t plane) noexcept;

    // How far a plane's width and height shift right from the image's: NV12 chroma is 1 (half size), and 0 otherwise.
    [[nodiscard]] int32_t PlaneExtentShiftOf(lodestone::TextureFormat format, int32_t plane) noexcept;

    // The scalar class that a shader reads from a format, or writes to it as a color target. Lodestone has no signed
    // integer format yet.
    enum class FormatClass : uint8_t
    {
        Invalid = 0,
        Float = 1,
        Depth = 2,
        Uint = 3
    };

    // Unorm, snorm, sRGB and float formats are Float.
    [[nodiscard]] FormatClass FormatClassOf(lodestone::TextureFormat format) noexcept;

    // The components that a texel holds: 1 to 4, and 0 for no format. A depth format holds 1.
    [[nodiscard]] int32_t ComponentCountOf(lodestone::TextureFormat format) noexcept;

    // The shim from foundation's ImageFormat: content the compiler imports, or a format the app chooses at run time
    // from what the device supports. No value when Lodestone has no such format; that is a request to Lodestone.
    [[nodiscard]] std::optional<lodestone::TextureFormat> ToTextureFormat(const ImageFormat& format) noexcept;

    // The other way, for Realize, which creates images through RhiResources. No value for a format that
    // ToTextureFormat never gives.
    [[nodiscard]] std::optional<ImageFormat> ToImageFormat(lodestone::TextureFormat format) noexcept;

    // The enumerator name, for diagnostics. Stages never format a string, so a sink prints this name.
    [[nodiscard]] std::string_view TextureFormatName(lodestone::TextureFormat format) noexcept;

}

#endif // !DIAMOND_DOGS_LOOM_FORMATS_HPP
