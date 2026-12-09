#include "OceanTypes.hpp"

#include <algorithm>

namespace ocean
{

    void WriteMorphConstants(const CdlodSettings& settings, OceanFrameConstants& frame) noexcept
    {
        const float morphRangePerScale = settings.LodDistanceScale * (1.0f - settings.MorphStartRatio);
        frame.MorphStartPerScale = settings.LodDistanceScale * (1.0f + settings.MorphStartRatio);
        frame.InvMorphRangePerScale = 1.0f / std::max(morphRangePerScale, 1e-4f);
    }

}
