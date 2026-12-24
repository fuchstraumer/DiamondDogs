#pragma once
#ifndef DIAMOND_DOGS_RHI_DEVICE_FAULT_REPORTER_HPP
#define DIAMOND_DOGS_RHI_DEVICE_FAULT_REPORTER_HPP
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vulkan/vulkan_core.h>

namespace rhi
{

class DeviceAddressLog;
class Result;

/** @brief Returns the text for one fault. `address_log` can be null: the text then has the raw addresses only. */
[[nodiscard]] std::string FormatDeviceFault(const VkDeviceFaultInfoKHR& fault, const DeviceAddressLog* address_log);
/** @brief As above, for VK_EXT_device_fault. `counts` has the lengths of the arrays in `fault`. */
[[nodiscard]] std::string FormatDeviceFault(const VkDeviceFaultCountsEXT& counts, const VkDeviceFaultInfoEXT& fault, const DeviceAddressLog* address_log);

/** @brief Prints what the driver knows about a device loss, and which resources the bad addresses belong to. One for each
 *  device. It uses only what the device enabled, so with neither fault extension it installs no handler. */
class DeviceFaultReporter
{
public:
    struct CreateInfo
    {
        VkInstance Instance{ VK_NULL_HANDLE };
        VkDevice Device{ VK_NULL_HANDLE };
        // VK_KHR_device_fault. It wins when the device has both
        bool FaultReportsKhr{ false };
        // VK_EXT_device_fault
        bool FaultInfoExt{ false };
        // VK_EXT_device_address_binding_report, and an instance with VK_EXT_debug_utils
        bool AddressBindings{ false };
    };

    explicit DeviceFaultReporter(const CreateInfo& create_info);
    /** @brief Runs after vkDestroyDevice, because the driver reports unbinds until then. */
    ~DeviceFaultReporter();
    DeviceFaultReporter(const DeviceFaultReporter&) = delete;
    DeviceFaultReporter& operator=(const DeviceFaultReporter&) = delete;

    /** @brief Stops ReportDeviceLoss from reaching this device. Call it before vkDestroyDevice. */
    void Detach() noexcept;
    /** @brief Prints the report to stderr, once per device. A second thread that calls it waits until the text is out, so
     *  that it does not end the process halfway through. */
    void Report(const Result& device_loss_result, const char* message);
    /** @brief Returns an empty string when the device does not report address bindings. */
    [[nodiscard]] std::string DescribeAddress(uint64_t address) const;

private:
    enum class ReportState : uint32_t
    {
        Invalid = 0,
        Waiting,
        Printing,
        Done,
    };

    [[nodiscard]] std::string readFaults() const;
    void createBindingMessenger();

    VkInstance instance;
    VkDevice device;
    PFN_vkGetDeviceFaultReportsKHR getFaultReports{ nullptr };
    PFN_vkGetDeviceFaultInfoEXT getFaultInfo{ nullptr };
    PFN_vkDestroyDebugUtilsMessengerEXT destroyMessenger{ nullptr };
    VkDebugUtilsMessengerEXT messenger{ VK_NULL_HANDLE };
    std::unique_ptr<DeviceAddressLog> addressLog;
    std::atomic<ReportState> state{ ReportState::Waiting };
};

}

#endif // !DIAMOND_DOGS_RHI_DEVICE_FAULT_REPORTER_HPP
