#include "DestroyAndWait.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include <chrono>
#include <cstdint>
#include <iostream>

namespace
{

    // how long one Tick gets before the next one
    constexpr uint64_t k_TickIntervalNs = 1'000'000ull;

}

bool DestroyAndWait(ResourceContext& resources, const GraphicsResource& resource, uint64_t timeout_ns)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout_ns);
    const rhi::OperationFuture destroyed = resources.DestroyResource(resource);
    rhi::FutureState state = rhi::FutureState::Pending;

    while (state == rhi::FutureState::Pending && std::chrono::steady_clock::now() < deadline)
    {
        resources.Tick({});
        state = resources.Wait(destroyed, k_TickIntervalNs);
    }

    if (state != rhi::FutureState::Complete)
    {
        std::cerr << "DestroyAndWait: the resource was not freed\n";
        return false;
    }

    return true;
}
