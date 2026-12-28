#pragma once
#ifndef DIAMOND_DOGS_LOOM_DECLARATIONS_HPP
#define DIAMOND_DOGS_LOOM_DECLARATIONS_HPP
#include "LoomKeys.hpp"
#include "LoomFormats.hpp"
#include "math/MathStorage.hpp"
#include "ResourceTypes.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

namespace loom
{

    enum class ResourceLifetime : uint8_t
    {
        Invalid = 0,
        Frame = 1,
        Persistent = 2
    };

    // Upload, on a buffer: the CPU writes it with Graph::Write, passes only read it, and it keeps its last contents
    enum class CpuAccess : uint8_t
    {
        Invalid = 0,
        None = 1,
        Upload = 2,
        Readback = 3
    };

    enum class OnNoHistory : uint8_t
    {
        Invalid = 0,
        Skip = 1,
        Clear = 2
    };
    
    // The queue a pass asks for. AsyncCompute runs on the compute queue that RealizeInputs gives; with none (and on
    // WebGPU) the pass runs on the graphics queue. An AsyncCompute pass is a Dispatch pass, or a Record pass with only
    // compute and transfer uses (LM124).
    enum class QueueAffinity : uint8_t
    {
        Invalid = 0,
        Graphics = 1,
        AsyncCompute = 2,
    };

    enum class RunPolicy : uint8_t
    {
        Invalid = 0,
        EveryFrame = 1,
        Once = 2,
        WhenInputsChange = 3,
        OnTrigger = 4, // graph.Trigger(key) fires this item
    };

    // How a Bind changes the reflected access (V1). A modifier may remove access, never add it (LM303).
    enum class AccessModifier : uint8_t
    {
        Invalid = 0,
        ReadOnly = 1,
        WriteOnly = 2
    };

    // Thin shim type to allow us to represent lodestone::AxisValue without leaking lodestone
    // includes outside of loom::
    struct AxisValue
    {
        struct EnumName
        {
            std::string Name;
        };

        struct InterfaceName
        {
            std::string Name;
        };


        static AxisValue Unsigned(uint32_t value) noexcept;
        static AxisValue Boolean(bool value) noexcept;
        static AxisValue EnumCase(std::string_view value) noexcept;
        static AxisValue Interface(std::string_view value) noexcept;
        // std::monostate gives us a default invalid state for this
        std::variant<std::monostate, uint32_t, bool, EnumName, InterfaceName> Value;
    };

    struct SizeSource
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Derived = 1,
            Bytes = 2
        };
        Kind Kind{ Kind::Invalid };
        int64_t Size{ -1 };     // signed, so a negative byte count reaches Freeze as itself (LM109), not wrapped

        static SizeSource Derived() noexcept;
        static SizeSource Bytes(int64_t byte_count) noexcept;

    };

    struct ExtentSource
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Derived = 1,
            Fixed = 2,
            Target = 3
        };
        
        Kind Kind{ Kind::Invalid };
        int32_t Width{ -1 };
        int32_t Height{ -1 };
        int32_t Depth{ -1 };
        KeyRef Target;          // OfTarget only
        float Scale{ 1.0f };

        static ExtentSource Derived() noexcept;
        static ExtentSource Fixed(int32_t width, int32_t height, int32_t depth) noexcept;
        static ExtentSource OfTarget(FrameTargetKey target, float scale) noexcept;
    };

    struct MipSource
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Loaded = 1,
            Generated = 2,
            None = 3
        };
        // loaded from init data or computed, most likely? what else...
        Kind Kind{ Kind::Invalid };
        int32_t Count{ 1 };
        static MipSource One() noexcept;
        // Requests fully generated mip levels for the resource, down to 1x1
        static MipSource Full() noexcept; 
        // Generated mip levels of given count
        static MipSource Levels(int32_t count) noexcept;
    };

    // The array layer count of an image. Derived reads the count that a binding states (ls_extent_3d on an array
    // texture); Fixed states it, and Size checks it against every stated count (LM401).
    struct LayerSource
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Derived = 1,
            Fixed = 2
        };

        Kind Kind{ Kind::Invalid };
        int32_t Count{ -1 };

        static LayerSource Derived() noexcept;
        static LayerSource Fixed(int32_t count) noexcept;
    };

    struct BufferDeclaration
    {
        ResourceKey<Buffer> Key;
        ResourceLifetime Lifetime{ ResourceLifetime::Invalid };
        SizeSource Size;
        CpuAccess Cpu{ CpuAccess::Invalid };
        int32_t HistoryDepth{ 0 };
        OnNoHistory NoHistoryAction{ OnNoHistory::Invalid };
    };

    struct ImageDeclaration
    {
        ResourceKey<Image> Key;
        ResourceLifetime Lifetime{ ResourceLifetime::Invalid };
        lodestone::TextureFormat Format{ k_NoTextureFormat };   // ToTextureFormat converts foundation's ImageFormat
        ExtentSource Extent;
        MipSource Mips;
        LayerSource Layers;
        CpuAccess Cpu{ CpuAccess::Invalid };
        int32_t HistoryDepth{ 0 };
        OnNoHistory NoHistoryAction{ OnNoHistory::Invalid };
    };

    // A view: a key of its own over part of a parent image (README "Views, same-as bindings and aliases"). It is not a
    // resource row: a bind of the view is a bind of the parent, so the parent's readiness and barriers cover it. Size
    // derives its format and extent from the parent. Only Plane is supported now: the other fields must say "the whole
    // parent" (FirstMip 0, MipCount k_AllMips, FirstLayer 0, LayerCount k_AllLayers, Format k_NoTextureFormat), or
    // Freeze reports LM118.
    inline constexpr int32_t k_AllMips = -1;
    inline constexpr int32_t k_AllLayers = -1;

    struct ImageViewDeclaration
    {
        ResourceKey<Image> Key;
        ResourceKey<Image> Of;
        int32_t Plane{ -1 };        // the plane of a multi-planar parent (NV12: 0 luma, 1 chroma)
        int32_t FirstMip{ 0 };
        int32_t MipCount{ k_AllMips };
        int32_t FirstLayer{ 0 };
        int32_t LayerCount{ k_AllLayers };
        lodestone::TextureFormat Format{ k_NoTextureFormat };  // derived from the parent

        // The whole of one plane
        static ImageViewDeclaration OfPlane(ResourceKey<Image> key, ResourceKey<Image> of, int32_t plane) noexcept;
    };

    struct SamplerDeclaration
    {
        ResourceKey<Sampler> Key;
        SamplerCreateInfo CreateInfo;
    };

    // What the caller promises about an imported image. Bind and Size check bindings against it at compile time,
    // before the image exists, and Realize checks the supplied image against it when its future is Created (LM701).
    struct ImageExpectation
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Exact = 1,          // extent and mip count are known when the graph is built
            AnyExtent = 2       // extent and mip count come with the content, as for a texture loaded from disk
        };

        Kind Kind{ Kind::Invalid };
        lodestone::TextureFormat Format{ k_NoTextureFormat };
        int32_t Width{ -1 };
        int32_t Height{ -1 };
        int32_t Depth{ -1 };
        int32_t MipLevels{ -1 };
        int32_t Layers{ -1 };

        static ImageExpectation Exact(lodestone::TextureFormat format, int32_t width, int32_t height, int32_t depth,
            int32_t mip_levels, int32_t layers) noexcept;
        static ImageExpectation AnyExtent(lodestone::TextureFormat format, int32_t layers) noexcept;
    };

    struct ImportDeclaration
    {
        ResourceKey<Image> Key;
        ImageExpectation Expectation;
    };

    // An imported buffer: the caller creates it, and Supply gives it to the graph (CC-R3). Size checks the bindings
    // against ByteSize at compile time, as for a declared buffer with SizeSource::Bytes.
    struct BufferImportDeclaration
    {
        ResourceKey<Buffer> Key;
        int64_t ByteSize{ -1 };     // signed, so a negative count reaches Freeze as itself (LM109)
    };

    // What a frame target shows when the pass that writes it is skipped (Q4), so the frame still presents.
    struct OutputFallback
    {
        enum class Kind : uint8_t
        {
            Invalid = 0,
            Clear = 1,
            KeepLast = 2        // the last image the target presented
        };

        Kind Kind{ Kind::Invalid };
        math::Float4 ClearColor{ 0.0f, 0.0f, 0.0f, 0.0f };    // in the target's own encoding, Clear only

        static OutputFallback Clear(float red, float green, float blue, float alpha) noexcept;
        // KeepLast costs nothing: when no pass writes the target, Loom does not acquire it and does not present it, so
        // the compositor (or the canvas) keeps showing the last frame. No copy of each frame is kept (step 7, round 2).
        static OutputFallback KeepLast() noexcept;
    };

    struct OutputDeclaration
    {
        FrameTargetKey Target;
        OutputFallback OnSkip;
    };
}

#endif // !DIAMOND_DOGS_LOOM_DECLARATIONS_HPP
