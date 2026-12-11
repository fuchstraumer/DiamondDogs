#include "OceanTypes.hpp"

#include <algorithm>

namespace ocean
{

    MorphConstants ComputeMorphConstants(const CdlodSettings& settings) noexcept
    {
        const float morphRangePerScale = settings.LodDistanceScale * (1.0f - settings.MorphStartRatio);

        return MorphConstants
        {
            .StartPerScale = settings.LodDistanceScale * (1.0f + settings.MorphStartRatio),
            .InvRangePerScale = 1.0f / std::max(morphRangePerScale, 1e-4f),
        };
    }

}
