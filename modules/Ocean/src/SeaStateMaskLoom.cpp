#include "SeaStateMaskLoom.hpp"
#include "Declarations.hpp"
#include "GpuPyramidLoom.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "Ocean.host.hpp"
#include "OceanSettings.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "math/MathStorage.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ocean
{
    namespace
    {
        namespace host = ocean_shaders::SeaStateMask;

        // the texel count of one side. It is pinned as the SEA_STATE_MASK_SIZE axis of SeaStateMask.slang (256, 512 or
        // 1024). 1024 gives 8 m texels over the default 8192 m tile, for firm slick edges. A later graphics setting can
        // lower it
        constexpr int32_t k_MaskResolution = 1024;

        constexpr loom::ResourceKey<loom::Image> SeaStateMask{ "Ocean.SeaStateMask" };
        constexpr loom::SequenceKey MaskSequence{ "Ocean.SeaStateMask.Sequence" };
        constexpr loom::PassKey MaskPass{ "Ocean.SeaStateMask.Generate" };
        constexpr loom::PassKey MaskMipsPass{ "Ocean.SeaStateMask.Mips" };
        constexpr loom::AnchorKey MaskDoneAnchor{ "Ocean.SeaStateMask.Done" };
        constexpr loom::ParamsKey<HostSeaStateMaskParams> MaskParams{ "Ocean.SeaStateMask.Params" };
    }

    void OceanSeaStateMaskGraph::Declare(loom::GraphBuilder& graph, pyramid::LoomMipChain* mip_chain)
    {
        const loom::MipSource mips = (mip_chain != nullptr) ? loom::MipSource::Full() : loom::MipSource::One();

        graph.Declare(loom::ImageDeclaration
        {
            .Key = SeaStateMask,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RG16Float,
            .Extent = loom::ExtentSource::Fixed(k_MaskResolution, k_MaskResolution, 1),
            .Mips = mips,
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const auto maskSequence = [mip_chain](loom::SequenceBuilder& sequence)
        {
            const auto generate = [](loom::DispatchBuilder& pass)
            {
                namespace ep = host::SeaStateMaskCS;
                pass.Shader("SeaStateMask", "SeaStateMaskCS");
                pass.Pin("SEA_STATE_MASK_SIZE", loom::AxisValue::Unsigned(static_cast<uint32_t>(k_MaskResolution)));
                pass.Bind(ep::SeaStateMaskOut, SeaStateMask, loom::AccessModifier::WriteOnly);
                pass.Params(MaskParams);
                pass.DispatchThreads(k_MaskResolution, k_MaskResolution, 1);
            };

            sequence.AddDispatch(MaskPass,
                                 loom::RunPolicy::WhenInputsChange,
                                 loom::QueueAffinity::Graphics,
                                 generate);

            if (mip_chain != nullptr)
            {
                pyramid::AddMipChain(sequence, MaskMipsPass, loom::RunPolicy::WhenInputsChange, *mip_chain);
            }

            sequence.ExposeAnchor(MaskDoneAnchor);
        };

        graph.AddSequence(MaskSequence, maskSequence);
    }

    void OceanSeaStateMaskGraph::SetParams(loom::Graph& graph,
                                           const SeaStateMaskSettings& settings,
                                           float wind_direction_radians)
    {
        HostSeaStateMaskParams params{};
        params.Push.WorldSizeMeters = settings.WorldSize;
        params.Push.Frequency = 1.0f / std::max(settings.FeatureSize, 1.0f);
        params.Push.Lacunarity = settings.Lacunarity;
        params.Push.Gain = settings.Gain;
        params.Push.OctaveCount = settings.OctaveCount;
        params.Push.Seed = settings.Seed;
        params.Push.UseBillow = settings.UseBillow ? 1 : 0;
        params.Push.WindDirectionRadians = wind_direction_radians;
        params.Push.Anisotropy = EffectiveAnisotropy(settings);
        params.Push.WarpScale = WarpScale(settings);
        graph.Set(MaskParams, params);
    }

    math::Float2 OceanSeaStateMaskGraph::DriftOffset(const SeaStateMaskSettings& settings,
                                                     float wind_direction_radians,
                                                     double simulation_time) noexcept
    {
        // the same axes as the foam's wind drift (ComputeFoamDriftVelocity): x = cos, z = sin
        const double distance = static_cast<double>(settings.DriftSpeed) * simulation_time;
        const double size = std::max(static_cast<double>(settings.WorldSize), 1.0);
        const double x = std::fmod(distance * std::cos(wind_direction_radians), size);
        const double z = std::fmod(distance * std::sin(wind_direction_radians), size);
        return math::Float2{ static_cast<float>(x), static_cast<float>(z) };
    }

    float OceanSeaStateMaskGraph::EffectiveAnisotropy(const SeaStateMaskSettings& settings) noexcept
    {
        const float steady = std::clamp(settings.WindSteadiness, 0.0f, 1.0f);
        const float longest = std::max(settings.Anisotropy, 1.0f);
        return std::lerp(std::min(1.5f, longest), longest, steady);
    }

    float OceanSeaStateMaskGraph::WarpScale(const SeaStateMaskSettings& settings) noexcept
    {
        return std::lerp(1.5f, 0.5f, std::clamp(settings.WindSteadiness, 0.0f, 1.0f));
    }

    loom::ResourceKey<loom::Image> OceanSeaStateMaskGraph::MaskKey() noexcept
    {
        return SeaStateMask;
    }

    loom::PassKey OceanSeaStateMaskGraph::MaskPassKey() noexcept
    {
        return MaskPass;
    }

    loom::AnchorKey OceanSeaStateMaskGraph::GetAnchor() noexcept
    {
        return MaskDoneAnchor;
    }
}
