#include "RockCracks.hpp"
#include "math/MathWide.hpp"
#include <cmath>
#include <cstddef>

namespace
{
    // massive rock at this strain and less, crushed rock at the other and more
    constexpr float k_MassiveStrain = 0.02f;
    constexpr float k_CrushedStrain = 2.0f;
    constexpr float k_MassiveJointsLog10 = -1.0f;
    constexpr float k_CrushedJointsLog10 = 1.398f;
}

namespace planet::patch
{
    std::vector<float> JointsPerMetreLog10(std::span<const float> cold_strain, std::span<const float> thickness_km, float sea_floor_km)
    {
        std::vector<float> joints(cold_strain.size());
        const float massiveLog10 = std::log10(k_MassiveStrain);
        const math::FloatVector8 slope = math::FloatVector8::Replicate((k_CrushedJointsLog10 - k_MassiveJointsLog10) / (std::log10(k_CrushedStrain) - massiveLog10));
        const math::FloatVector8 massive = math::FloatVector8::Replicate(k_MassiveStrain);
        const math::FloatVector8 crushed = math::FloatVector8::Replicate(k_CrushedStrain);
        const math::FloatVector8 massiveStart = math::FloatVector8::Replicate(massiveLog10);
        const math::FloatVector8 massiveJoints = math::FloatVector8::Replicate(k_MassiveJointsLog10);
        const math::FloatVector8 beltJoints = math::FloatVector8::Replicate(k_BeltJointsLog10);
        const math::FloatVector8 seaFloorKm = math::FloatVector8::Replicate(sea_floor_km);

        for (size_t i = 0u; i < cold_strain.size(); i += 8u)
        {
            const math::FloatVector8 strain = math::FloatVector8::Load(cold_strain.data() + i).Max(massive).Min(crushed);
            const math::FloatVector8 land = (strain.Log10() - massiveStart).MultiplyAdd(slope, massiveJoints);
            const math::VectorMask8 isLand = math::FloatVector8::Load(thickness_km.data() + i).CompareGreater(seaFloorKm);
            math::Select(isLand, beltJoints, land).Store(joints.data() + i);
        }

        return joints;
    }
}
