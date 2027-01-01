#include "SphereSurfaceReadback.hpp"
#include "ResourceTypes.hpp"
#include "SphereConstants.hpp"
#include "SphereGpu.hpp"
#include "SphereSurfaceUpdate.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "SphereTypes.hpp"
#include <cstdio>
#include <cstring>
#include <print>
#include <span>
#include <string_view>
#include <vector>

namespace continuum::sphere
{

SurfaceReadback::SurfaceReadback(ResourceContext& _resources) noexcept :
    resources{ _resources },
    copies{}
{
}

SurfaceReadback::~SurfaceReadback()
{
    for (const Field& field : copies)
    {
        WaitAndDestroy(resources, field.Staging);
    }
}

bool SurfaceReadback::Create(const SimBuffers& bufs, SurfaceFields& fields)
{
    return add(bufs.Thickness, "Sphere.ReadThickness", Need::Always, fields.ThicknessKm)
        && add(bufs.DynamicTopo, "Sphere.ReadDynamicTopo", Need::Always, fields.DynamicTopoKm)
        && add(bufs.Vel, "Sphere.ReadVel", Need::Always, fields.VelKmPerMy)
        && add(bufs.OceanElev, "Sphere.ReadOceanElev", Need::Always, fields.OceanElevKm)
        && add(bufs.OceanState, "Sphere.ReadOceanState", Need::Always, fields.OceanState)
        && add(bufs.FlexureOffset, "Sphere.ReadFlexure", Need::Always, fields.FlexureKm)
        && add(bufs.Arc, "Sphere.ReadArc", Need::SlowProcesses, fields.ArcState)
        && add(bufs.MarkerHistory, "Sphere.ReadMarkerHistory", Need::SlowProcesses, fields.MarkerHistory)
        && add(bufs.RockTimes, "Sphere.ReadRockTimes", Need::SlowProcesses, fields.RockTimes)
        && add(bufs.Trait, "Sphere.ReadTrait", Need::Rifts, fields.TraitMass);
}

bool SurfaceReadback::CopyOnGpu(const loom::Graph& graph, bool is_slow, bool wants_rifts)
{
    const rhi::GpuWait last = graph.LastSubmit();
    const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
    std::vector<rhi::OperationFuture> replies;
    replies.reserve(copies.size());

    for (Field& field : copies)
    {
        field.IsCopied = field.When == Need::Always || (is_slow && (field.When == Need::SlowProcesses || wants_rifts));

        if (field.IsCopied)
        {
            replies.push_back(resources.CopyBufferContents(field.Source, field.Staging, std::span{ &afterGraph, 1u }));
        }
    }

    bool allDone = true;

    for (rhi::OperationFuture& reply : replies)
    {
        allDone = resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete && allDone;
    }

    if (!allDone)
    {
        std::println(stderr, "PlanetContinuumSphere: a copy of the surface fields failed");
    }

    return allDone;
}

bool SurfaceReadback::Collect()
{
    for (const Field& field : copies)
    {
        if (!field.IsCopied)
        {
            continue;
        }

        const size_t bytes = field.Values->size() * sizeof(float);
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(field.Staging, bytes, 0u);

        if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::println(stderr, "PlanetContinuumSphere: the map of a surface field failed");
            return false;
        }

        std::memcpy(field.Values->data(), mapReply.Get(), bytes);
        rhi::OperationFuture unmapReply = resources.UnmapBuffer(field.Staging, bytes, 0u);

        if (resources.Wait(unmapReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return false;
        }
    }

    return true;
}

bool SurfaceReadback::add(GraphicsResource source, std::string_view name, Need when, std::vector<float>& values)
{
    // a field that nobody needs has an empty vector
    if (values.empty())
    {
        return true;
    }

    Field field
    {
        .Source = source,
        .Staging = {},
        .Values = &values,
        .When = when,
        .IsCopied = false,
    };

    if (!CreateReadbackBuffer(resources, values.size() * sizeof(float), name, field.Staging))
    {
        return false;
    }

    copies.push_back(field);
    return true;
}

}
