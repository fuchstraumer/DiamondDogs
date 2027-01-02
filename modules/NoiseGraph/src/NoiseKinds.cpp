#include "NoiseKinds.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "GpuKind.hpp"
#include "GpuKindTypes.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include <algorithm>
#include <cassert>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>

static_assert(foundation::reflect::EnumCasesCoverEnumerators<noise::Basis>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<noise::CellularMetric>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<noise::CellularOutput>());

namespace
{
    using namespace noise;

    constexpr std::string_view k_SourceModule{ "NoiseSourceNodes" };
    constexpr std::string_view k_ValueModule{ "NoiseValueNodes" };

    // The uniform structs of the entry points. They have only 4-byte members, so they have no padding on
    // either side. Loom checks the size of each one (LM704).
    struct GridUniforms
    {
        float OriginX{ 0.0f };
        float OriginY{ 0.0f };
        float Spacing{ 0.0f };
    };

    struct OctaveUniforms
    {
        int32_t Basis{ 0 };
        float Frequency{ 0.0f };
        float Lacunarity{ 0.0f };
        int32_t OctaveCount{ 0 };
        uint32_t Seed{ 0 };
        int32_t RotateOctaves{ 0 };
    };

    struct GainUniforms
    {
        GridUniforms Grid;
        OctaveUniforms Octaves;
        float Gain{ 0.0f };
    };

    struct RidgedMultiUniforms
    {
        GridUniforms Grid;
        OctaveUniforms Octaves;
        float Offset{ 0.0f };
        float Gain{ 0.0f };
        float SpectralExponent{ 0.0f };
    };

    struct SwissUniforms
    {
        GridUniforms Grid;
        OctaveUniforms Octaves;
        float Gain{ 0.0f };
        float WarpStrength{ 0.0f };
        int32_t CompoundingWarp{ 0 };
        int32_t WarpFalloff{ 0 };
        int32_t SmoothClamp{ 0 };
    };

    struct JordanUniforms
    {
        GridUniforms Grid;
        OctaveUniforms Octaves;
        float FirstGain{ 0.0f };
        float Gain{ 0.0f };
        float FirstWarp{ 0.0f };
        float Warp{ 0.0f };
        float FirstDamp{ 0.0f };
        float Damp{ 0.0f };
        float DampScale{ 0.0f };
    };

    struct CellularUniforms
    {
        GridUniforms Grid;
        float Frequency{ 0.0f };
        float Jitter{ 0.0f };
        float Density{ 0.0f };
        int32_t Metric{ 0 };
        float MinkowskiExponent{ 0.0f };
        int32_t Output{ 0 };
        uint32_t Seed{ 0 };
    };

    struct TwoFloats
    {
        float First{ 0.0f };
        float Second{ 0.0f };
    };

    struct SelectUniforms
    {
        float Lower{ 0.0f };
        float Upper{ 0.0f };
        float Falloff{ 0.0f };
    };

    // float2 has an alignment of 8 in the shader
    struct alignas(8) CurveUniforms
    {
        std::array<ControlPoint, k_MaxControlPoints> Points{};
        int32_t Count{ 0 };
        int32_t Padding{ 0 };
    };

    struct alignas(8) TerraceUniforms
    {
        std::array<ControlPoint, k_MaxControlPoints> Levels{};
        int32_t Count{ 0 };
        int32_t Padding{ 0 };
        int32_t Invert{ 0 };
        int32_t EndPadding{ 0 };
    };

    using OutputShape = std::expected<std::array<cc::GpuImageShape, 1>, std::string>;

    [[nodiscard]] GridUniforms UniformsOf(const GridArea& grid) noexcept;
    [[nodiscard]] OctaveUniforms UniformsOf(const OctaveParams& octaves) noexcept;
    // The shaders count from 0, and 0 is Invalid here.
    template<typename E>
    [[nodiscard]] int32_t ShaderValueOf(E value) noexcept;

    [[nodiscard]] OutputShape ShapeOf(const GridArea& grid);
    [[nodiscard]] OutputShape ShapeOf(std::span<const cc::GpuImageShape> inputs);

    // What is wrong with the parameters of a node, as a text for its author. The ranges of single fields are
    // in Describe<>, and a parameter panel applies them. These here compare fields.
    template<typename P>
    [[nodiscard]] std::optional<std::string> ProblemOf(const P& params);
    [[nodiscard]] std::optional<std::string> ProblemOf(const ClampParams& params);
    [[nodiscard]] std::optional<std::string> ProblemOf(const SelectParams& params);
    [[nodiscard]] std::optional<std::string> ProblemOf(const CurveParams& params);
    [[nodiscard]] std::optional<std::string> ProblemOf(const TerraceParams& params);

    template<size_t N>
    [[nodiscard]] consteval std::array<cc::Slot, N> FieldSlots(const std::array<std::string_view, N>& names)
    {
        std::array<cc::Slot, N> slots;

        for (size_t index = 0; index < N; ++index)
        {
            slots[index] = cc::Slot
            {
                .Name = names[index],
                .Use = cc::SlotUse::Required,
                .Accepts = cc::ArtifactKind::GpuImage,
                .Payload = cc::field::k_FieldPayload,
            };
        }

        return slots;
    }

    // What all nodes have. Self is the kind.
    template<typename Self, typename P, typename U>
    struct NodeBase
    {
        static constexpr uint32_t Version{ 1 };
        using Params = P;
        using ShaderParams = U;
        static constexpr cc::GpuInputUse GpuInputUsage{ cc::GpuInputUse::Recorded };
        static constexpr std::array Outputs
        {
            cc::Output{ cc::field::k_FieldOutput, cc::ArtifactKind::GpuImage, cc::field::k_FieldPayload },
        };
        static constexpr std::array OutputBindings{ std::string_view{ "Output" } };

        static foundation::Task<cc::KindResult> Run(const P& params, cc::Inputs inputs, cc::Context& context)
        {
            return cc::GpuRun<Self>(params, inputs, context);
        }
    };

    // A node with no input. Its parameters have a GridArea.
    template<typename Self, typename P, typename U>
    struct SourceNode : NodeBase<Self, P, U>
    {
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array<std::string_view, 0> SlotBindings{};
        static constexpr std::string_view ShaderModule{ k_SourceModule };

        static OutputShape OutputShapes(const P& params, std::span<const cc::GpuImageShape>)
        {
            return ShapeOf(params.Grid);
        }

        static uint64_t GpuMemoryBytes(const P& params, const cc::Inputs&)
        {
            const OutputShape shape = ShapeOf(params.Grid);

            // the run then fails with the text of the problem
            return shape.has_value() ? cc::ByteSizeOf(shape->front()) : 0;
        }
    };

    // A node that maps each texel of its inputs. Self has the Slots and their SlotBindings.
    template<typename Self, typename P, typename U>
    struct ValueNode : NodeBase<Self, P, U>
    {
        static constexpr std::string_view ShaderModule{ k_ValueModule };

        static OutputShape OutputShapes(const P& params, std::span<const cc::GpuImageShape> inputs)
        {
            std::optional<std::string> problem = ProblemOf(params);

            if (problem.has_value())
            {
                return std::unexpected(std::move(*problem));
            }

            return ShapeOf(inputs);
        }

        static uint64_t GpuMemoryBytes(const P&, const cc::Inputs& inputs)
        {
            return inputs.Get(0).GpuByteSize;
        }
    };

    template<typename Self, typename P, typename U>
    struct OneInputNode : ValueNode<Self, P, U>
    {
        static constexpr std::array SlotBindings{ std::string_view{ "Source" } };
        static constexpr std::array Slots = FieldSlots(SlotBindings);
    };

    template<typename Self>
    struct TwoInputNode : ValueNode<Self, NoParams, cc::NoShaderParams>
    {
        static constexpr std::array SlotBindings{ std::string_view{ "Left" }, std::string_view{ "Right" } };
        static constexpr std::array Slots = FieldSlots(SlotBindings);

        static cc::NoShaderParams ToShaderParams(const NoParams&) noexcept
        {
            return {};
        }
    };

    struct FbmKind : SourceNode<FbmKind, FbmParams, GainUniforms>
    {
        static constexpr std::string_view Name{ "noise.Fbm" };
        static constexpr std::string_view EntryPoint{ "FbmNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct BillowKind : SourceNode<BillowKind, BillowParams, GainUniforms>
    {
        static constexpr std::string_view Name{ "noise.Billow" };
        static constexpr std::string_view EntryPoint{ "BillowNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct RidgedMultiKind : SourceNode<RidgedMultiKind, RidgedMultiParams, RidgedMultiUniforms>
    {
        static constexpr std::string_view Name{ "noise.RidgedMulti" };
        static constexpr std::string_view EntryPoint{ "RidgedMultiNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct SwissKind : SourceNode<SwissKind, SwissParams, SwissUniforms>
    {
        static constexpr std::string_view Name{ "noise.Swiss" };
        static constexpr std::string_view EntryPoint{ "SwissNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct JordanKind : SourceNode<JordanKind, JordanParams, JordanUniforms>
    {
        static constexpr std::string_view Name{ "noise.Jordan" };
        static constexpr std::string_view EntryPoint{ "JordanNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct CellularKind : SourceNode<CellularKind, CellularParams, CellularUniforms>
    {
        static constexpr std::string_view Name{ "noise.Cellular" };
        static constexpr std::string_view EntryPoint{ "CellularNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct ConstantKind : SourceNode<ConstantKind, ConstantParams, float>
    {
        static constexpr std::string_view Name{ "noise.Constant" };
        static constexpr std::string_view EntryPoint{ "ConstantNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct ScaleBiasKind : OneInputNode<ScaleBiasKind, ScaleBiasParams, TwoFloats>
    {
        static constexpr std::string_view Name{ "noise.ScaleBias" };
        static constexpr std::string_view EntryPoint{ "ScaleBiasNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct AbsKind : OneInputNode<AbsKind, NoParams, cc::NoShaderParams>
    {
        static constexpr std::string_view Name{ "noise.Abs" };
        static constexpr std::string_view EntryPoint{ "AbsNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct InvertKind : OneInputNode<InvertKind, NoParams, cc::NoShaderParams>
    {
        static constexpr std::string_view Name{ "noise.Invert" };
        static constexpr std::string_view EntryPoint{ "InvertNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct ClampKind : OneInputNode<ClampKind, ClampParams, TwoFloats>
    {
        static constexpr std::string_view Name{ "noise.Clamp" };
        static constexpr std::string_view EntryPoint{ "ClampNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct ExponentKind : OneInputNode<ExponentKind, ExponentParams, float>
    {
        static constexpr std::string_view Name{ "noise.Exponent" };
        static constexpr std::string_view EntryPoint{ "ExponentNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct CurveKind : OneInputNode<CurveKind, CurveParams, CurveUniforms>
    {
        static constexpr std::string_view Name{ "noise.Curve" };
        static constexpr std::string_view EntryPoint{ "CurveNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct TerraceKind : OneInputNode<TerraceKind, TerraceParams, TerraceUniforms>
    {
        static constexpr std::string_view Name{ "noise.Terrace" };
        static constexpr std::string_view EntryPoint{ "TerraceNodeCS" };
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct AddKind : TwoInputNode<AddKind>
    {
        static constexpr std::string_view Name{ "noise.Add" };
        static constexpr std::string_view EntryPoint{ "AddNodeCS" };
    };

    struct MultiplyKind : TwoInputNode<MultiplyKind>
    {
        static constexpr std::string_view Name{ "noise.Multiply" };
        static constexpr std::string_view EntryPoint{ "MultiplyNodeCS" };
    };

    struct MinKind : TwoInputNode<MinKind>
    {
        static constexpr std::string_view Name{ "noise.Min" };
        static constexpr std::string_view EntryPoint{ "MinNodeCS" };
    };

    struct MaxKind : TwoInputNode<MaxKind>
    {
        static constexpr std::string_view Name{ "noise.Max" };
        static constexpr std::string_view EntryPoint{ "MaxNodeCS" };
    };

    struct PowerKind : ValueNode<PowerKind, NoParams, cc::NoShaderParams>
    {
        static constexpr std::string_view Name{ "noise.Power" };
        static constexpr std::string_view EntryPoint{ "PowerNodeCS" };
        static constexpr std::array SlotBindings{ std::string_view{ "Base" },
                                                  std::string_view{ "ExponentField" } };
        static constexpr std::array Slots = FieldSlots(std::array<std::string_view, 2>{ "Base", "Exponent" });
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct BlendKind : ValueNode<BlendKind, NoParams, cc::NoShaderParams>
    {
        static constexpr std::string_view Name{ "noise.Blend" };
        static constexpr std::string_view EntryPoint{ "BlendNodeCS" };
        static constexpr std::array<std::string_view, 3> SlotBindings{ "Left", "Right", "Control" };
        static constexpr std::array Slots = FieldSlots(SlotBindings);
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    struct SelectKind : ValueNode<SelectKind, SelectParams, SelectUniforms>
    {
        static constexpr std::string_view Name{ "noise.Select" };
        static constexpr std::string_view EntryPoint{ "SelectNodeCS" };
        static constexpr std::array<std::string_view, 3> SlotBindings{ "Inside", "Outside", "Control" };
        static constexpr std::array Slots = FieldSlots(SlotBindings);
        static ShaderParams ToShaderParams(const Params& params) noexcept;
    };

    template<cc::GpuKind... Kinds>
    struct KindList
    {
    };

    // Every kind is here and nowhere else, so a new source cannot miss the area of the graph.
    using NoiseKindList =
        KindList<FbmKind, BillowKind, RidgedMultiKind, SwissKind, JordanKind, CellularKind, ConstantKind,
                 ScaleBiasKind, AbsKind, InvertKind, ClampKind, ExponentKind, CurveKind, TerraceKind,
                 AddKind, MultiplyKind, MinKind, MaxKind, PowerKind, BlendKind, SelectKind>;

    template<cc::GpuKind... Kinds>
    void RegisterAll(KindList<Kinds...> kinds, cc::GpuBatch& batch, cc::KindRegistry& registry,
                     std::vector<cc::Diagnostic>& problems);

    // Writes the area into params if it holds a P that has a grid. Returns false if it does not.
    template<typename P>
    [[nodiscard]] bool SetGrid(cc::ParamsBox& params, const GridArea& area);
    template<cc::GpuKind... Kinds>
    void SetGridOfAny(KindList<Kinds...> kinds, cc::ParamsBox& params, const GridArea& area);
}

namespace noise
{
    std::vector<cc::Diagnostic> RegisterNoiseKinds(cc::GpuBatch& batch, cc::KindRegistry& registry)
    {
        std::vector<cc::Diagnostic> problems;
        RegisterAll(NoiseKindList{}, batch, registry, problems);

        return problems;
    }

    cc::ParamsBox WithGridArea(const cc::ParamsBox& node_params, const cc::ParamsBox& grid_area)
    {
        cc::ParamsBox params{ node_params };
        const GridArea* const area = grid_area.As<GridArea>();
        assert(area != nullptr && "the settings of a noise graph are a GridArea");

        SetGridOfAny(NoiseKindList{}, params, *area);

        return params;
    }
}

namespace
{
    template<typename P>
    bool SetGrid(cc::ParamsBox& params, const GridArea& area)
    {
        if constexpr (requires(P& candidate) { candidate.Grid; })
        {
            if (params.As<P>() != nullptr)
            {
                static_cast<P*>(params.MutableData())->Grid = area;

                return true;
            }
        }

        return false;
    }

    template<cc::GpuKind... Kinds>
    void SetGridOfAny(KindList<Kinds...>, cc::ParamsBox& params, const GridArea& area)
    {
        [[maybe_unused]] const bool isSource = (SetGrid<typename Kinds::Params>(params, area) || ...);
    }

    GridUniforms UniformsOf(const GridArea& grid) noexcept
    {
        return GridUniforms
        {
            .OriginX = grid.OriginX,
            .OriginY = grid.OriginY,
            .Spacing = grid.Extent / static_cast<float>(grid.Width),
        };
    }

    OctaveUniforms UniformsOf(const OctaveParams& octaves) noexcept
    {
        return OctaveUniforms
        {
            .Basis = ShaderValueOf(octaves.Basis),
            .Frequency = octaves.Frequency,
            .Lacunarity = octaves.Lacunarity,
            .OctaveCount = octaves.OctaveCount,
            .Seed = octaves.Seed,
            .RotateOctaves = octaves.RotateOctaves ? 1 : 0,
        };
    }

    template<typename E>
    int32_t ShaderValueOf(E value) noexcept
    {
        return static_cast<int32_t>(value) - 1;
    }

    OutputShape ShapeOf(const GridArea& grid)
    {
        const uint64_t sampleCount = uint64_t{ grid.Width } * grid.Height;

        if (sampleCount == 0 || sampleCount > cc::field::k_MaxSampleCount)
        {
            return std::unexpected(
                std::format("{} x {} is not a size; each side must be at least 1, and the field at "
                            "most {} samples",
                            grid.Width,
                            grid.Height,
                            cc::field::k_MaxSampleCount));
        }

        return std::array{ cc::GpuImageShape{ .Width = grid.Width, .Height = grid.Height } };
    }

    OutputShape ShapeOf(std::span<const cc::GpuImageShape> inputs)
    {
        for (const cc::GpuImageShape& input : inputs)
        {
            if (input != inputs.front())
            {
                return std::unexpected(
                    std::format("one input is {} x {} and another {} x {}; the sizes must be equal",
                                inputs.front().Width,
                                inputs.front().Height,
                                input.Width,
                                input.Height));
            }
        }

        return std::array{ inputs.front() };
    }

    template<typename P>
    std::optional<std::string> ProblemOf(const P&)
    {
        return std::nullopt;
    }

    std::optional<std::string> ProblemOf(const ClampParams& params)
    {
        if (params.Lower <= params.Upper)
        {
            return std::nullopt;
        }

        return std::format("Lower ({}) is above Upper ({})", params.Lower, params.Upper);
    }

    std::optional<std::string> ProblemOf(const SelectParams& params)
    {
        if (params.Lower <= params.Upper)
        {
            return std::nullopt;
        }

        return std::format("Lower ({}) is above Upper ({})", params.Lower, params.Upper);
    }

    std::optional<std::string> ProblemOf(const CurveParams& params)
    {
        if (params.Points.size() < k_MinCurvePoints || params.Points.size() > k_MaxControlPoints)
        {
            return std::format("a curve has {} to {} points, and this one has {}",
                               k_MinCurvePoints,
                               k_MaxControlPoints,
                               params.Points.size());
        }

        if (std::ranges::adjacent_find(params.Points, std::ranges::greater_equal{}, &ControlPoint::Input) !=
            params.Points.end())
        {
            return "each Input of a curve must be larger than the one before";
        }

        return std::nullopt;
    }

    std::optional<std::string> ProblemOf(const TerraceParams& params)
    {
        if (params.Levels.size() < k_MinTerraceLevels || params.Levels.size() > k_MaxControlPoints)
        {
            return std::format("a terrace has {} to {} levels, and this one has {}",
                               k_MinTerraceLevels,
                               k_MaxControlPoints,
                               params.Levels.size());
        }

        if (std::ranges::adjacent_find(params.Levels, std::ranges::greater_equal{}) != params.Levels.end())
        {
            return "each level of a terrace must be larger than the one before";
        }

        return std::nullopt;
    }

    GainUniforms FbmKind::ToShaderParams(const Params& params) noexcept
    {
        return GainUniforms{ .Grid = UniformsOf(params.Grid),
                             .Octaves = UniformsOf(params.Octaves),
                             .Gain = params.Gain };
    }

    GainUniforms BillowKind::ToShaderParams(const Params& params) noexcept
    {
        return GainUniforms{ .Grid = UniformsOf(params.Grid),
                             .Octaves = UniformsOf(params.Octaves),
                             .Gain = params.Gain };
    }

    RidgedMultiUniforms RidgedMultiKind::ToShaderParams(const Params& params) noexcept
    {
        return RidgedMultiUniforms
        {
            .Grid = UniformsOf(params.Grid),
            .Octaves = UniformsOf(params.Octaves),
            .Offset = params.Offset,
            .Gain = params.Gain,
            .SpectralExponent = params.SpectralExponent,
        };
    }

    SwissUniforms SwissKind::ToShaderParams(const Params& params) noexcept
    {
        return SwissUniforms
        {
            .Grid = UniformsOf(params.Grid),
            .Octaves = UniformsOf(params.Octaves),
            .Gain = params.Gain,
            .WarpStrength = params.WarpStrength,
            .CompoundingWarp = params.CompoundingWarp ? 1 : 0,
            .WarpFalloff = params.WarpFalloff ? 1 : 0,
            .SmoothClamp = params.SmoothClamp ? 1 : 0,
        };
    }

    JordanUniforms JordanKind::ToShaderParams(const Params& params) noexcept
    {
        return JordanUniforms
        {
            .Grid = UniformsOf(params.Grid),
            .Octaves = UniformsOf(params.Octaves),
            .FirstGain = params.FirstGain,
            .Gain = params.Gain,
            .FirstWarp = params.FirstWarp,
            .Warp = params.Warp,
            .FirstDamp = params.FirstDamp,
            .Damp = params.Damp,
            .DampScale = params.DampScale,
        };
    }

    CellularUniforms CellularKind::ToShaderParams(const Params& params) noexcept
    {
        return CellularUniforms
        {
            .Grid = UniformsOf(params.Grid),
            .Frequency = params.Frequency,
            .Jitter = params.Jitter,
            .Density = params.Density,
            .Metric = ShaderValueOf(params.Metric),
            .MinkowskiExponent = params.MinkowskiExponent,
            .Output = ShaderValueOf(params.Output),
            .Seed = params.Seed,
        };
    }

    float ConstantKind::ToShaderParams(const Params& params) noexcept
    {
        return params.Value;
    }

    TwoFloats ScaleBiasKind::ToShaderParams(const Params& params) noexcept
    {
        return TwoFloats{ params.Scale, params.Bias };
    }

    cc::NoShaderParams AbsKind::ToShaderParams(const Params&) noexcept
    {
        return {};
    }

    cc::NoShaderParams InvertKind::ToShaderParams(const Params&) noexcept
    {
        return {};
    }

    TwoFloats ClampKind::ToShaderParams(const Params& params) noexcept
    {
        return TwoFloats{ params.Lower, params.Upper };
    }

    float ExponentKind::ToShaderParams(const Params& params) noexcept
    {
        return params.Exponent;
    }

    // OutputShapes() runs first, and refuses more points than there is room for.
    CurveUniforms CurveKind::ToShaderParams(const Params& params) noexcept
    {
        CurveUniforms uniforms{ .Count = static_cast<int32_t>(params.Points.size()) };
        std::ranges::copy(params.Points, uniforms.Points.begin());

        return uniforms;
    }

    TerraceUniforms TerraceKind::ToShaderParams(const Params& params) noexcept
    {
        TerraceUniforms uniforms{ .Count = static_cast<int32_t>(params.Levels.size()),
                                  .Invert = params.Invert ? 1 : 0 };
        std::ranges::copy(params.Levels,
                          std::ranges::transform_view{ uniforms.Levels, &ControlPoint::Input }.begin());

        return uniforms;
    }

    cc::NoShaderParams PowerKind::ToShaderParams(const Params&) noexcept
    {
        return {};
    }

    cc::NoShaderParams BlendKind::ToShaderParams(const Params&) noexcept
    {
        return {};
    }

    SelectUniforms SelectKind::ToShaderParams(const Params& params) noexcept
    {
        return SelectUniforms{ .Lower = params.Lower, .Upper = params.Upper, .Falloff = params.Falloff };
    }

    template<cc::GpuKind... Kinds>
    void RegisterAll(KindList<Kinds...>, cc::GpuBatch& batch, cc::KindRegistry& registry,
                     std::vector<cc::Diagnostic>& problems)
    {
        const auto keepProblem = [&problems](std::expected<cc::KindId, cc::Diagnostic> registered)
        {
            if (!registered.has_value())
            {
                problems.push_back(std::move(registered.error()));
            }
        };

        (keepProblem(cc::RegisterGpuKind<Kinds>(batch, registry)), ...);
    }
}
