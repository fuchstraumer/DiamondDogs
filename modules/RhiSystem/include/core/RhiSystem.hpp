#pragma once
#ifndef DIAMOND_DOGS_RHI_SYSTEM_HPP
#define DIAMOND_DOGS_RHI_SYSTEM_HPP
#include "RhiFlags.hpp"
#include "ShaderManifestDevice.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#ifdef RHI_SYSTEM_USE_DEBUG_INFO_CONF
constexpr static bool RHI_SYSTEM_USE_DEBUG_INFO = true;
#else
constexpr static bool RHI_SYSTEM_USE_DEBUG_INFO = false;
#endif

#ifdef RHI_SYSTEM_VALIDATION_ENABLED_CONF
constexpr static bool RHI_SYSTEM_VALIDATION_ENABLED = true;
#else
constexpr static bool RHI_SYSTEM_VALIDATION_ENABLED = false;
#endif

#ifdef RHI_SYSTEM_DEBUG_INFO_THREAD_ID_CONF
constexpr static bool RHI_SYSTEM_DEBUG_INFO_THREAD_ID = true;
#else
constexpr static bool RHI_SYSTEM_DEBUG_INFO_THREAD_ID = false;
#endif

namespace rhi
{

class Instance;
class Device;
struct RhiSystemImpl;
struct InstanceStartInfo;
struct DeviceStartInfo;
struct RhiSystemResult;

class RhiSystem
{
public:

    /** @brief Construct empty, then StartInstance and StartDevice. bootstrap's DeviceStage is the usual caller. */
    RhiSystem() noexcept;
    ~RhiSystem();
    RhiSystem(const RhiSystem&) = delete;
    RhiSystem& operator=(const RhiSystem&) = delete;

    /** @brief Creates the instance and, with validation, the debug messenger. Fails with InstanceExtensionMissing
     *  before vkCreateInstance when a Required extension is not offered. */
    [[nodiscard]] RhiSystemResult StartInstance(const InstanceStartInfo& start_info);
    /** @brief Plans every physical device, chooses the best one that meets every Required need, and creates the
     *  device with the planned extensions and safe-maximal enabled features. Fails with NoDeviceMeetsRequirements,
     *  naming the first unmet need of the best device, when none meets them. */
    [[nodiscard]] RhiSystemResult StartDevice(const DeviceStartInfo& start_info);

    /** @brief Answers from the enabled set, never from the physical device, so that a variant filter cannot pick
     *  code that needs a capability the device was created without. Aliases count as their primary name. */
    [[nodiscard]] bool SupportsCapability(std::string_view capability_name) const noexcept;
    /** @brief The shape of lodestone::manifest::CapabilitySupportFn. `user` is the RhiSystem. */
    [[nodiscard]] static bool SupportsCapabilityFn(void* user, std::string_view capability_name) noexcept;
    /** @brief Returns the sorted primary names of the enabled capabilities. */
    [[nodiscard]] std::span<const std::string> EnabledCapabilities() const noexcept;
    /** @brief The compute and push constant limits of the device, for the variant filter. */
    [[nodiscard]] const lodestone::manifest::DeviceLimits& Limits() const noexcept;

    void Destroy();

    [[nodiscard]] Instance* GetInstance() noexcept;
    [[nodiscard]] Device* GetDevice() noexcept;
    [[nodiscard]] uint32_t GetVulkanApiVersion() const noexcept;

private:

    void createDebugUtilsMessenger();

    std::unique_ptr<RhiSystemImpl> impl;
    std::unique_ptr<Instance> vulkanInstance;
    std::unique_ptr<Device> logicalDevice;
    uint32_t vulkanApiVersion{ 0u };
    std::vector<std::string> enabledCapabilities;
    lodestone::manifest::DeviceLimits deviceLimits;

};

}

#endif //!DIAMOND_DOGS_RHI_SYSTEM_HPP
