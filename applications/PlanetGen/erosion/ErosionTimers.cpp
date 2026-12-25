#include "ErosionTimers.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <string>
#include <string_view>

namespace
{
    using planet::erosion::HostStage;

    [[nodiscard]] std::string_view NameOf(HostStage stage);
}

namespace planet::erosion
{
    void StageTimes::Add(HostStage stage, int64_t nanoseconds) noexcept
    {
        if (stage != HostStage::Invalid)
        {
            nanosecondsOf[static_cast<size_t>(stage)] += nanoseconds;
        }
    }

    int64_t StageTimes::Nanoseconds(HostStage stage) const noexcept
    {
        return nanosecondsOf[static_cast<size_t>(stage)];
    }

    void StageTimes::Print(std::string_view label, int32_t steps) const
    {
        int64_t total = 0;

        for (const int64_t ns : nanosecondsOf)
        {
            total += ns;
        }

        const double perStep = 1.0e-6 / static_cast<double>(std::max(steps, 1));
        const double percent = 100.0 / static_cast<double>(std::max(total, int64_t{ 1 }));
        std::string text = std::format("PlanetErosionPatch: host time of {} ({:.2f} s, {} steps)\n",
                                       label, static_cast<double>(total) * 1.0e-9, steps);

        for (size_t s = 0u; s < nanosecondsOf.size(); ++s)
        {
            const double ns = static_cast<double>(nanosecondsOf[s]);

            if (nanosecondsOf[s] > 0)
            {
                text += std::format("  {:<16} {:8.1f} ms {:5.1f} %  {:8.3f} ms/step\n",
                                    NameOf(static_cast<HostStage>(s)), ns * 1.0e-6, ns * percent, ns * perStep);
            }
        }

        std::cout << text;
    }

    StageTimer::StageTimer(StageTimes& times, HostStage stage) noexcept :
        times{ times },
        watch{},
        stage{ stage }
    {
    }

    StageTimer::~StageTimer()
    {
        times.Add(stage, watch.ElapsedNanoseconds());
    }

    void StageTimer::Begin(HostStage stage) noexcept
    {
        times.Add(this->stage, watch.ElapsedNanoseconds());
        watch.Restart();
        this->stage = stage;
    }

    void StageTimer::Pause() noexcept
    {
        Begin(HostStage::Invalid);
    }
}

namespace
{
    std::string_view NameOf(HostStage stage)
    {
        switch (stage)
        {
        case HostStage::Setup:
            return "setup";
        case HostStage::Submit:
            return "submit";
        case HostStage::GpuWait:
            return "gpu wait";
        case HostStage::Readback:
            return "readback";
        case HostStage::Anchor:
            return "anchor, border";
        case HostStage::Frames:
            return "frames";
        case HostStage::LakeInputs:
            return "lake inputs";
        case HostStage::LakeReceivers:
            return "lake receivers";
        case HostStage::LakeFlats:
            return "lake flats";
        case HostStage::LakePools:
            return "lake pools";
        case HostStage::LakeSaddles:
            return "lake saddles";
        case HostStage::LakeSettle:
            return "lake settle";
        case HostStage::LakeLevels:
            return "lake levels";
        case HostStage::LakeFlood:
            return "lake flood";
        case HostStage::LakeSpillways:
            return "lake spillways";
        case HostStage::BareFlood:
            return "glacier way out";
        case HostStage::Upload:
            return "upload";
        case HostStage::Outputs:
            return "outputs";
        case HostStage::Invalid:
            [[fallthrough]];
        case HostStage::Count:
            break;
        }

        return "invalid";
    }
}
