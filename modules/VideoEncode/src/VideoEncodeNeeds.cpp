#include "VideoEncodeNeeds.hpp"
#include "DeviceRequirements.hpp"
#include <span>

namespace video
{
    namespace
    {
        constexpr bootstrap::Need k_Needs[]
        {
            bootstrap::Need
            {
                .Name = "VK_KHR_video_queue",
                .Kind = bootstrap::NeedKind::DeviceExtension,
                .Level = bootstrap::NeedLevel::Wanted,
            },
            bootstrap::Need
            {
                .Name = "VK_KHR_video_encode_queue",
                .Kind = bootstrap::NeedKind::DeviceExtension,
                .Level = bootstrap::NeedLevel::Wanted,
            },
            bootstrap::Need
            {
                .Name = "VK_KHR_video_encode_h265",
                .Kind = bootstrap::NeedKind::DeviceExtension,
                .Level = bootstrap::NeedLevel::Wanted,
            },
            bootstrap::Need
            {
                .Name = "VkPhysicalDeviceFeatures.shaderStorageImageExtendedFormats",
                .Kind = bootstrap::NeedKind::DeviceFeature,
                .Level = bootstrap::NeedLevel::Wanted,
            },
        };
    }

    std::span<const bootstrap::Need> VideoEncodeNeeds() noexcept
    {
        return k_Needs;
    }
}
