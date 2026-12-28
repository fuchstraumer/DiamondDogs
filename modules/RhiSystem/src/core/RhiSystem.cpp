#include "RhiSystem.hpp"
#include "DebugUtilFns.hpp"
#include "Device.hpp"
#include "DevicePlanner.hpp"
#include "ExtensionWrangler.hpp"
#include "Instance.hpp"
#include "RhiHandle.hpp"
#include "RhiSystemStart.hpp"
#include "ShaderManifestDevice.hpp"
#include "VulkanCapabilityTable.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <format>
#include <utility>
#include <vector>

#include "RhiFlags.hpp"
#include "vulkan/vk_platform.h"
#include "vulkan/vulkan_core.h"
#include <vulkan/vk_enum_string_helper.h>

namespace
{
    VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
                                                               VkDebugUtilsMessageTypeFlagBitsEXT message_type,
                                                               const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
                                                               void* user_data);

    [[nodiscard]] rhi::RhiSystemResult StartResult(rhi::RhiSystemResultCode code, std::string_view subject, std::string detail);
    // the best-scored plan, among the plans that meet every Required need when `only_complete` is true
    [[nodiscard]] const rhi::DevicePlan* BestPlan(const std::vector<rhi::DevicePlan>& plans, bool only_complete) noexcept;

    VkDebugUtilsMessengerCreateInfoEXT MessengerCreateInfo() noexcept
    {
        return VkDebugUtilsMessengerCreateInfoEXT
        {
            VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            nullptr,
            0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            reinterpret_cast<PFN_vkDebugUtilsMessengerCallbackEXT>(DebugUtilsMessengerCallback),
            nullptr
        };
    }
}

namespace rhi
{
    struct RhiSystemImpl
    {
        VkDebugUtilsMessengerEXT DebugUtilsMessenger{ VK_NULL_HANDLE };
        PFN_vkDestroyDebugUtilsMessengerEXT DestroyDebugUtilsMessenger{ nullptr };
    };

    RhiSystem::RhiSystem() noexcept :
        impl{ std::make_unique<RhiSystemImpl>() }
    {
    }

    RhiSystem::~RhiSystem()
    {
        Destroy();
    }

    RhiSystemResult RhiSystem::StartInstance(const InstanceStartInfo& start_info)
    {
        if (vulkanInstance)
        {
            return StartResult(RhiSystemResultCode::AlreadyStarted, "", "StartInstance ran twice without Destroy");
        }

        vulkanApiVersion = ExtensionWrangler::ToVulkanApiVersion(start_info.VkVersion);

        // a wrangler with no physical device answers for instance extensions
        const ExtensionWrangler wrangler(vulkanApiVersion, VK_NULL_HANDLE);
        std::vector<std::string> required;
        std::vector<std::string> wanted;

        for (const DeviceNeed& need : start_info.Extensions)
        {
            if (need.Level == DeviceNeedLevel::Wanted)
            {
                wanted.emplace_back(need.Name);
                continue;
            }

            if (!wrangler.IsExtensionSupported(need.Name))
            {
                vulkanApiVersion = 0u;
                return StartResult(RhiSystemResultCode::InstanceExtensionMissing,
                                    need.Name,
                                    "neither the loader nor an enabled layer offers it");
            }

            required.emplace_back(need.Name);
        }

        const ResolvedExtensions resolved = wrangler.ResolveInstanceExtensions(required, wanted);
        const VkDebugUtilsMessengerCreateInfoEXT messengerInfo = MessengerCreateInfo();

        vulkanInstance = std::make_unique<Instance>(std::string{ start_info.ApplicationName },
                                                    std::string{ start_info.EngineName },
                                                    start_info.AppVersion,
                                                    start_info.EngineVersion,
                                                    vulkanApiVersion,
                                                    start_info.ValidationLevel,
                                                    resolved.Enabled,
                                                    RHI_SYSTEM_VALIDATION_ENABLED ? &messengerInfo : nullptr);

        if (!vulkanInstance->Handle().IsValid())
        {
            Destroy();
            return StartResult(RhiSystemResultCode::InstanceCreateFailed, "", "vkCreateInstance failed");
        }

        // before the device, so that device creation messages reach our callback
        createDebugUtilsMessenger();
        return StartResult(RhiSystemResultCode::Success, "", "");
    }

    RhiSystemResult RhiSystem::StartDevice(const DeviceStartInfo& start_info)
    {
        if (!vulkanInstance)
        {
            return StartResult(RhiSystemResultCode::InstanceNotStarted, "", "StartDevice needs StartInstance first");
        }

        if (logicalDevice)
        {
            return StartResult(RhiSystemResultCode::AlreadyStarted, "", "StartDevice ran twice without Destroy");
        }

        const VkInstance instance = vulkanInstance->Handle().As<VkInstance>();
        uint32_t physicalDeviceCount = 0u;

        vkEnumeratePhysicalDevices(instance, &physicalDeviceCount, nullptr);

        std::vector<VkPhysicalDevice> physicalDevices(physicalDeviceCount);

        vkEnumeratePhysicalDevices(instance, &physicalDeviceCount, physicalDevices.data());

        if (physicalDevices.empty())
        {
            return StartResult(RhiSystemResultCode::NoPhysicalDevice, "", "the instance reports no physical device");
        }

        std::vector<DevicePlan> plans;
        plans.reserve(physicalDevices.size());
        for (const VkPhysicalDevice physicalDevice : physicalDevices)
        {
            plans.push_back(PlanDevice(physicalDevice, vulkanApiVersion, start_info));
        }

        const DevicePlan* chosen = BestPlan(plans, true);

        if (chosen == nullptr)
        {
            const DevicePlan* closest = BestPlan(plans, false);

            return StartResult(RhiSystemResultCode::NoDeviceMeetsRequirements,
                                closest->UnmetNeed,
                                std::format("{}: {}", closest->DeviceName, closest->UnmetReason));
        }

        // Resolve dependencies of the planned extensions and split core extensions out of the enabled list.
        const ExtensionWrangler deviceWrangler(vulkanApiVersion, chosen->PhysicalDevice);
        ExtensionWrangler::Result<ResolvedExtensions> resolved =
            deviceWrangler.ResolveDeviceExtensions(chosen->Extensions, {});

        if (!resolved.has_value())
        {
            return StartResult(
                RhiSystemResultCode::DeviceCreateFailed,
                "",
                std::format("Failed to resolve device extension dependencies: {}", static_cast<int>(resolved.error())));
        }

        std::vector<const char*> enabledPointers;
        enabledPointers.reserve(resolved->Enabled.size());

        for (const std::string& name : resolved->Enabled)
        {
            enabledPointers.push_back(name.c_str());
        }

        // the plan is not const: the device takes its feature chain by move
        DevicePlan& plan = plans[static_cast<size_t>(chosen - plans.data())];
        const PhysicalDeviceHandle physicalDevice{ reinterpret_cast<uint64_t>(plan.PhysicalDevice) };

        logicalDevice = std::make_unique<Device>(vulkanInstance.get(),
                                                 plan.ApiVersion,
                                                 physicalDevice,
                                                 enabledPointers,
                                                 std::move(resolved->Core),
                                                 std::move(plan.Enabled));

        if (!logicalDevice->Handle().IsValid())
        {
            logicalDevice.reset();
            return StartResult(RhiSystemResultCode::DeviceCreateFailed, "", std::format("vkCreateDevice failed on {}", plan.DeviceName));
        }

        enabledCapabilities = std::move(plan.EnabledCapabilities);
        deviceLimits = plan.Limits;
        return StartResult(RhiSystemResultCode::Success, "", "");
    }

    bool RhiSystem::SupportsCapability(std::string_view capability_name) const noexcept
    {
        const std::string_view primaryName = lodestone::vulkan::PrimaryCapabilityName(capability_name);

        return std::ranges::binary_search(enabledCapabilities, primaryName, std::less<>{});
    }

    bool RhiSystem::SupportsCapabilityFn(void* user, std::string_view capability_name) noexcept
    {
        return static_cast<const RhiSystem*>(user)->SupportsCapability(capability_name);
    }

    std::span<const std::string> RhiSystem::EnabledCapabilities() const noexcept
    {
        return enabledCapabilities;
    }

    const lodestone::manifest::DeviceLimits& RhiSystem::Limits() const noexcept
    {
        return deviceLimits;
    }

    bool RhiSystemResult::Succeeded() const noexcept
    {
        return Code == RhiSystemResultCode::Success;
    }

    std::string_view ToString(RhiSystemResultCode code) noexcept
    {
        switch (code)
        {
        case RhiSystemResultCode::Success:
            return "Success";
        case RhiSystemResultCode::AlreadyStarted:
            return "AlreadyStarted";
        case RhiSystemResultCode::InstanceNotStarted:
            return "InstanceNotStarted";
        case RhiSystemResultCode::InstanceExtensionMissing:
            return "InstanceExtensionMissing";
        case RhiSystemResultCode::InstanceCreateFailed:
            return "InstanceCreateFailed";
        case RhiSystemResultCode::NoPhysicalDevice:
            return "NoPhysicalDevice";
        case RhiSystemResultCode::NoDeviceMeetsRequirements:
            return "NoDeviceMeetsRequirements";
        case RhiSystemResultCode::DeviceCreateFailed:
            return "DeviceCreateFailed";
        default:
            return "Invalid";
        }
    }

    void RhiSystem::Destroy()
    {
        // safe to call twice: the destructor calls it after an explicit Destroy
        logicalDevice.reset();
        // after the device, so that device destruction messages still reach our callback
        if (impl && impl->DebugUtilsMessenger != VK_NULL_HANDLE && vulkanInstance && impl->DestroyDebugUtilsMessenger != nullptr)
        {
            impl->DestroyDebugUtilsMessenger(vulkanInstance->Handle().As<VkInstance>(), impl->DebugUtilsMessenger, nullptr);
        }

        if (impl)
        {
            impl->DebugUtilsMessenger = VK_NULL_HANDLE;
            impl->DestroyDebugUtilsMessenger = nullptr;
        }

        vulkanInstance.reset();
        vulkanApiVersion = 0u;
        enabledCapabilities.clear();
        deviceLimits = lodestone::manifest::DeviceLimits{};
    }

    Instance* RhiSystem::GetInstance() noexcept
    {
        return vulkanInstance.get();
    }

    Device* RhiSystem::GetDevice() noexcept
    {
        return logicalDevice.get();
    }

    uint32_t RhiSystem::GetVulkanApiVersion() const noexcept
    {
        return vulkanApiVersion;
    }

    void RhiSystem::createDebugUtilsMessenger()
    {
        if constexpr (RHI_SYSTEM_VALIDATION_ENABLED)
        {
            if (!vulkanInstance->HasValidation() ||
                !vulkanInstance->HasExtension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME))
            {
                return;
            }

            const VkInstance instance = vulkanInstance->Handle().As<VkInstance>();
            const auto createFn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            impl->DestroyDebugUtilsMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));

            if (createFn == nullptr || impl->DestroyDebugUtilsMessenger == nullptr)
            {
                impl->DestroyDebugUtilsMessenger = nullptr;
                impl->DebugUtilsMessenger = VK_NULL_HANDLE;
                return;
            }

            const VkDebugUtilsMessengerCreateInfoEXT messengerInfo = MessengerCreateInfo();
            const VkResult result = createFn(instance, &messengerInfo, nullptr, &impl->DebugUtilsMessenger);

            if (result != VK_SUCCESS)
            {
                impl->DestroyDebugUtilsMessenger = nullptr;
                impl->DebugUtilsMessenger = VK_NULL_HANDLE;
                return;
            }
        }
    }

}

namespace
{
    rhi::RhiSystemResult StartResult(rhi::RhiSystemResultCode code, std::string_view subject, std::string detail)
    {
        return rhi::RhiSystemResult{ .Code = code, .Subject = std::string{ subject }, .Detail = std::move(detail) };
    }

    const rhi::DevicePlan* BestPlan(const std::vector<rhi::DevicePlan>& plans, bool only_complete) noexcept
    {
        const rhi::DevicePlan* best = nullptr;

        for (const rhi::DevicePlan& plan : plans)
        {
            if (only_complete && !plan.UnmetNeed.empty())
            {
                continue;
            }

            if (best == nullptr || plan.Score > best->Score)
            {
                best = &plan;
            }
        }

        return best;
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsMessengerCallback(VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
                                                               VkDebugUtilsMessageTypeFlagBitsEXT message_type,
                                                               const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
                                                               [[maybe_unused]] void* user_data)
    {
        // Loader messages (a stale implicit layer's JSON, a layer that VK_LOADER_LAYERS_DISABLE turned off) are not
        // validation: one labelled line, with no VUID and no object block, so they do not read as validation errors
        const bool isGeneral = (message_type & VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT) != 0;
        const bool isLoader = isGeneral && callback_data->pMessageIdName != nullptr &&
                              std::string_view{ callback_data->pMessageIdName } == "Loader Message";

        if (isLoader)
        {
            std::println(stdout, "[vulkan loader] {}", callback_data->pMessage);
            return VK_FALSE;
        }

        std::string outputMessage;

        if (callback_data->messageIdNumber != 0u)
        {
            outputMessage += std::format("VUID:{}:VUID_NAME:{}\n", callback_data->messageIdNumber, callback_data->pMessageIdName);
        }

        // fixed: this used to drop every message containing "CREATE", which hid all vkCreate* validation errors
        const std::string messageStr{ callback_data->pMessage };
        outputMessage += std::format("    Message: {}\n", messageStr);
        
        if (callback_data->queueLabelCount != 0u)
        {
            outputMessage += std::format("    Error occured in queue: {}\n", callback_data->pQueueLabels[0].pLabelName);
        }

        if (callback_data->cmdBufLabelCount != 0u)
        {
            outputMessage += "    Error occured executing command buffer(s): \n";
            for (uint32_t i = 0; i < callback_data->cmdBufLabelCount; ++i)
            {
                outputMessage += std::format("    {}\n", callback_data->pCmdBufLabels[i].pLabelName);
            }
        }
        
        if (callback_data->objectCount != 0u)
        {
            const auto& pObjects = callback_data->pObjects;
            outputMessage += "    Object(s) involved: \n";
            for (uint32_t i = 0; i < callback_data->objectCount; ++i)
            {
                if (pObjects[i].pObjectName != nullptr)
                {
                    outputMessage += std::format("        ObjectName: {}\n", pObjects[i].pObjectName);
                }
                else
                {
                    outputMessage += "        UNNAMED_OBJECT\n";
                }
                outputMessage += std::format("            ObjectType: {}\n", string_VkObjectType(pObjects[i].objectType));
                outputMessage += std::format("            ObjectHandle: {:x}\n", pObjects[i].objectHandle);
            }
        }

        const bool isError = (message_severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0;
        const bool isWarning = (message_severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0;
        const bool isInfo = (message_severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) != 0;

        if (isError || isWarning)
        {
            std::println(stderr, "{}", outputMessage);
        }
        else if (isInfo)
        {
            std::println(stdout, "{}", outputMessage);
        }

        return VK_FALSE;
    }

}
