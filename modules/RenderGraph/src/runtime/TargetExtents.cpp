#include "TargetExtents.hpp"
#include "LoomFrame.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace loom
{

namespace
{

    Extent2D RenderOf(const TargetExtents& state)
    {
        if (state.Target.IsEmpty() || state.Allocation.IsEmpty())
        {
            return Extent2D{};
        }

        const Extent2D scaled = ScaledExtent(state.Target, state.RenderScale);

        return Extent2D
        {
            .Width = std::min(scaled.Width, state.Allocation.Width),
            .Height = std::min(scaled.Height, state.Allocation.Height),
        };
    }

    // The render extent follows the other two; the change reported is the larger one
    ExtentChange UpdateRender(TargetExtents& state, ExtentChange change)
    {
        const Extent2D render = RenderOf(state);

        if (render == state.Render)
        {
            return change;
        }

        state.Render = render;
        return change == ExtentChange::Reallocate ? change : ExtentChange::Render;
    }

}

    ExtentChange UpdateTargetExtents(TargetExtents& state,
                                     Extent2D reported,
                                     double delta_seconds,
                                     double settle_seconds,
                                     bool resize_finished)
    {
        if (state.Allocation.IsEmpty() && !reported.IsEmpty())
        {
            state.Target = reported;
            state.Allocation = reported;
            state.StableSeconds = 0.0;
            return UpdateRender(state, ExtentChange::Reallocate);
        }

        if (reported != state.Target)
        {
            state.Target = reported;
            state.StableSeconds = 0.0;
        }
        else
        {
            state.StableSeconds += delta_seconds;
        }

        // a resize that settles again before its images swapped in replaces the pending extent
        const Extent2D aimed = state.Pending.IsEmpty() ? state.Allocation : state.Pending;
        const bool differs = !state.Target.IsEmpty() && state.Target != aimed;
        const bool settled = state.StableSeconds >= settle_seconds || resize_finished;

        if (differs && settled)
        {
            state.Pending = state.Target;
            UpdateRender(state, ExtentChange::None);
            return ExtentChange::Reallocate;
        }

        return UpdateRender(state, ExtentChange::None);
    }

    ExtentChange CommitAllocation(TargetExtents& state)
    {
        if (state.Pending.IsEmpty())
        {
            return ExtentChange::None;
        }

        state.Allocation = state.Pending;
        state.Pending = Extent2D{};
        return UpdateRender(state, ExtentChange::Reallocate);
    }

    void DropPendingAllocation(TargetExtents& state)
    {
        state.Pending = Extent2D{};
        state.StableSeconds = 0.0;
    }

    bool SetRenderScale(TargetExtents& state, float scale)
    {
        if (scale <= 0.0f || scale > 1.0f)
        {
            return false;
        }

        state.RenderScale = scale;
        state.Render = RenderOf(state);
        return true;
    }

    Extent2D ScaledExtent(Extent2D extent, float scale)
    {
        const auto scaleAxis = [scale](int32_t value)
        {
            const double scaled = std::round(static_cast<double>(value) * static_cast<double>(scale));
            return std::max(1, static_cast<int32_t>(scaled));
        };

        return Extent2D{ .Width = scaleAxis(extent.Width), .Height = scaleAxis(extent.Height) };
    }

    LoomTargetInfo TargetInfoOf(const TargetExtents& extents)
    {
        const float width = static_cast<float>(std::max(extents.Allocation.Width, 1));
        const float height = static_cast<float>(std::max(extents.Allocation.Height, 1));

        return LoomTargetInfo
        {
            .TargetExtent = { static_cast<uint32_t>(extents.Target.Width), static_cast<uint32_t>(extents.Target.Height) },
            .AllocationExtent = { static_cast<uint32_t>(extents.Allocation.Width),
                                  static_cast<uint32_t>(extents.Allocation.Height) },
            .RenderExtent = { static_cast<uint32_t>(extents.Render.Width), static_cast<uint32_t>(extents.Render.Height) },
            .RenderToAllocation = { static_cast<float>(extents.Render.Width) / width,
                                    static_cast<float>(extents.Render.Height) / height },
        };
    }

}
