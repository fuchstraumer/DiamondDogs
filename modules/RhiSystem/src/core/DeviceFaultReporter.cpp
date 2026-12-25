#include "DeviceFaultReporter.hpp"
#include "DeviceAddressLog.hpp"
#include "RhiAssert.hpp"
#include "RhiResult.hpp"
#include "vulkan/vk_platform.h"
#include "vulkan/vulkan_core.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <format>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    // about 3.5 MB. It exists only for a device that reports address bindings, which means a validation run
    constexpr int32_t k_AddressLogCapacity = 32768;
    // the driver can need a moment after the loss to write its first report
    constexpr uint64_t k_FirstReportTimeoutNs = 1'000'000'000u;
    constexpr int32_t k_MaxFaultReports = 32;

    // the newest device with a fault extension
    std::atomic<rhi::DeviceFaultReporter*> g_ActiveReporter{ nullptr };

    void DeviceLostHandler(const rhi::Result& device_loss_result, const char* message);
    [[nodiscard]] std::string_view AddressTypeName(VkDeviceFaultAddressTypeKHR type) noexcept;
    [[nodiscard]] std::string FaultFlagNames(VkDeviceFaultFlagsKHR flags);
    [[nodiscard]] std::string FormatAddress(const VkDeviceFaultAddressInfoKHR& address_info, const rhi::DeviceAddressLog* address_log);
    [[nodiscard]] std::string FormatVendorInfo(const VkDeviceFaultVendorInfoKHR& vendor_info);
    VKAPI_ATTR VkBool32 VKAPI_CALL AddressBindingCallback(VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
                                                          VkDebugUtilsMessageTypeFlagsEXT message_types,
                                                          const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
                                                          void* user_data);
}

namespace rhi
{

std::string FormatDeviceFault(const VkDeviceFaultInfoKHR& fault, const DeviceAddressLog* address_log)
{
    std::string text = std::format("  Fault (group {}): {}\n", fault.groupId, FaultFlagNames(fault.flags));

    if (fault.description[0] != '\0')
    {
        text += std::format("  Description: {}\n", fault.description);
    }

    text += FormatAddress(fault.faultAddressInfo, address_log);
    text += FormatAddress(fault.instructionAddressInfo, address_log);
    text += FormatVendorInfo(fault.vendorInfo);

    return text;
}

std::string FormatDeviceFault(const VkDeviceFaultCountsEXT& counts, const VkDeviceFaultInfoEXT& fault, const DeviceAddressLog* address_log)
{
    std::string text;

    // the RTX 4080's driver leaves it empty
    if (fault.description[0] != '\0')
    {
        text += std::format("  Description: {}\n", fault.description);
    }

    for (const VkDeviceFaultAddressInfoKHR& addressInfo : std::span{ fault.pAddressInfos, counts.addressInfoCount })
    {
        text += FormatAddress(addressInfo, address_log);
    }

    for (const VkDeviceFaultVendorInfoKHR& vendorInfo : std::span{ fault.pVendorInfos, counts.vendorInfoCount })
    {
        text += FormatVendorInfo(vendorInfo);
    }

    return text;
}

void ReportDeviceLoss(const Result& result, const char* message)
{
    if (result.IsDeviceLost() && g_DeviceLossHandler != nullptr)
    {
        g_DeviceLossHandler(result, message);
    }
}

DeviceFaultReporter::DeviceFaultReporter(const CreateInfo& create_info) :
    instance{ create_info.Instance },
    device{ create_info.Device }
{
    if (create_info.FaultReportsKhr)
    {
        getFaultReports = reinterpret_cast<PFN_vkGetDeviceFaultReportsKHR>(vkGetDeviceProcAddr(device, "vkGetDeviceFaultReportsKHR"));
    }

    // the EXT call returns undefined values once the KHR call has run, so a device uses one of them
    if (getFaultReports == nullptr && create_info.FaultInfoExt)
    {
        getFaultInfo = reinterpret_cast<PFN_vkGetDeviceFaultInfoEXT>(vkGetDeviceProcAddr(device, "vkGetDeviceFaultInfoEXT"));
    }

    if (create_info.AddressBindings)
    {
        addressLog = std::make_unique<DeviceAddressLog>(k_AddressLogCapacity);
        createBindingMessenger();
    }

    if (getFaultReports != nullptr || getFaultInfo != nullptr)
    {
        g_ActiveReporter.store(this, std::memory_order_release);
        g_DeviceLossHandler = DeviceLostHandler;
    }
}

DeviceFaultReporter::~DeviceFaultReporter()
{
    Detach();

    if (messenger != VK_NULL_HANDLE)
    {
        destroyMessenger(instance, messenger, nullptr);
    }
}

void DeviceFaultReporter::Detach() noexcept
{
    DeviceFaultReporter* expected = this;
    // another device can be the active one by now
    (void)g_ActiveReporter.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void DeviceFaultReporter::Report(const Result& device_loss_result, const char* message)
{
    ReportState expected = ReportState::Waiting;

    if (!state.compare_exchange_strong(expected, ReportState::Printing, std::memory_order_acq_rel))
    {
        state.wait(ReportState::Printing, std::memory_order_acquire);
        return;
    }

    const std::string text = std::format("[device fault] {}: {}\n{}", device_loss_result.GetMessage(), message, readFaults());

    std::print(stderr, "{}", text);
    std::fflush(stderr);
    state.store(ReportState::Done, std::memory_order_release);
    state.notify_all();
}

std::string DeviceFaultReporter::DescribeAddress(uint64_t address) const
{
    if (addressLog == nullptr)
    {
        return std::string{};
    }

    return addressLog->Describe(address, address);
}

std::string DeviceFaultReporter::readFaults() const
{
    std::string text;

    if (getFaultReports != nullptr)
    {
        // each report can be read once only, so there is no count query first
        for (int32_t i = 0; i < k_MaxFaultReports; ++i)
        {
            VkDeviceFaultInfoKHR fault{ .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR };
            uint32_t faultCount = 1u;
            const VkResult result = getFaultReports(device, i == 0 ? k_FirstReportTimeoutNs : 0u, &faultCount, &fault);

            if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || faultCount == 0u)
            {
                break;
            }

            text += FormatDeviceFault(fault, addressLog.get());
        }
    }
    else
    {
        VkDeviceFaultCountsEXT counts{ .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };

        if (getFaultInfo(device, &counts, nullptr) == VK_SUCCESS)
        {
            std::vector<VkDeviceFaultAddressInfoKHR> addressInfos(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoKHR> vendorInfos(counts.vendorInfoCount);
            VkDeviceFaultInfoEXT fault
            {
                .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
                .pAddressInfos = addressInfos.data(),
                .pVendorInfos = vendorInfos.data(),
            };

            // no crash dump: nothing here can read one
            counts.vendorBinarySize = 0u;

            const VkResult result = getFaultInfo(device, &counts, &fault);

            if (result == VK_SUCCESS || result == VK_INCOMPLETE)
            {
                text = FormatDeviceFault(counts, fault, addressLog.get());
            }
        }
    }

    if (text.empty())
    {
        text = "  The driver has no fault report for this loss.\n";
    }

    return text;
}

void DeviceFaultReporter::createBindingMessenger()
{
    const auto createMessenger =
        reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    destroyMessenger =
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));

    if (createMessenger == nullptr || destroyMessenger == nullptr)
    {
        return;
    }

    // its own messenger, because the drivers send these events as info messages and the main one drops those
    const VkDebugUtilsMessengerCreateInfoEXT messengerInfo
    {
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT,
        .pfnUserCallback = AddressBindingCallback,
        .pUserData = addressLog.get(),
    };

    if (createMessenger(instance, &messengerInfo, nullptr, &messenger) != VK_SUCCESS)
    {
        messenger = VK_NULL_HANDLE;
    }
}

}

namespace
{
    void DeviceLostHandler(const rhi::Result& device_loss_result, const char* message)
    {
        rhi::DeviceFaultReporter* reporter = g_ActiveReporter.load(std::memory_order_acquire);

        if (reporter != nullptr)
        {
            reporter->Report(device_loss_result, message);
        }
    }

    std::string_view AddressTypeName(VkDeviceFaultAddressTypeKHR type) noexcept
    {
        switch (type)
        {
        case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_KHR:
            return "none";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_KHR:
            return "invalid read";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_KHR:
            return "invalid write";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_KHR:
            return "invalid execute";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_KHR:
            return "instruction pointer, cause unknown";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_KHR:
            return "invalid instruction pointer";
        case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR:
            return "instruction pointer at the fault";
        default:
            return "unknown address type";
        }
    }

    std::string FaultFlagNames(VkDeviceFaultFlagsKHR flags)
    {
        struct FlagName
        {
            VkDeviceFaultFlagBitsKHR Bit;
            std::string_view Name;
        };

        constexpr FlagName k_FlagNames[]
        {
            { VK_DEVICE_FAULT_FLAG_DEVICE_LOST_KHR, "DeviceLost" },
            { VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR, "MemoryAddress" },
            { VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR, "InstructionAddress" },
            { VK_DEVICE_FAULT_FLAG_VENDOR_KHR, "VendorSpecificFault" },
            { VK_DEVICE_FAULT_FLAG_WATCHDOG_TIMEOUT_KHR, "WatchdogTimeout" },
            { VK_DEVICE_FAULT_FLAG_OVERFLOW_KHR, "Overflow" },
        };

        std::string names;

        for (const FlagName& flag : k_FlagNames)
        {
            if ((flags & flag.Bit) == 0u)
            {
                continue;
            }

            if (!names.empty())
            {
                names += " | ";
            }

            names += flag.Name;
        }

        return names.empty() ? std::string{ "no flags" } : names;
    }

    std::string FormatAddress(const VkDeviceFaultAddressInfoKHR& address_info, const rhi::DeviceAddressLog* address_log)
    {
        if (address_info.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_KHR)
        {
            return std::string{};
        }

        // the precision is a power of two: the real address is somewhere in that aligned block
        const uint64_t mask = address_info.addressPrecision > 1u ? address_info.addressPrecision - 1u : 0u;
        const uint64_t firstAddress = address_info.reportedAddress & ~mask;
        const uint64_t lastAddress = firstAddress + mask;
        // the type decides, not the field: NVIDIA's driver also puts instruction pointers in faultAddressInfo. those are in
        // shader code, where no resource is
        const bool isDataAccess = address_info.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_KHR ||
                                  address_info.addressType == VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_KHR;
        const std::string_view label = isDataAccess ? "Fault address" : "Instruction address";
        std::string text = std::format("  {}: {:#x} to {:#x} ({})\n", label, firstAddress, lastAddress, AddressTypeName(address_info.addressType));

        if (isDataAccess && address_log != nullptr)
        {
            text += address_log->Describe(firstAddress, lastAddress);
        }

        return text;
    }

    std::string FormatVendorInfo(const VkDeviceFaultVendorInfoKHR& vendor_info)
    {
        if (vendor_info.description[0] == '\0' && vendor_info.vendorFaultCode == 0u && vendor_info.vendorFaultData == 0u)
        {
            return std::string{};
        }

        return std::format("  Vendor: {} (code {:#x}, data {:#x})\n", vendor_info.description, vendor_info.vendorFaultCode, vendor_info.vendorFaultData);
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL AddressBindingCallback([[maybe_unused]] VkDebugUtilsMessageSeverityFlagBitsEXT message_severity,
                                                          [[maybe_unused]] VkDebugUtilsMessageTypeFlagsEXT message_types,
                                                          const VkDebugUtilsMessengerCallbackDataEXT* callback_data,
                                                          void* user_data)
    {
        rhi::DeviceAddressLog* log = static_cast<rhi::DeviceAddressLog*>(user_data);
        const VkBaseInStructure* next = static_cast<const VkBaseInStructure*>(callback_data->pNext);

        while (next != nullptr && next->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
        {
            next = next->pNext;
        }

        if (next == nullptr)
        {
            return VK_FALSE;
        }

        const VkDeviceAddressBindingCallbackDataEXT& binding = *reinterpret_cast<const VkDeviceAddressBindingCallbackDataEXT*>(next);

        for (const VkDebugUtilsObjectNameInfoEXT& object : std::span{ callback_data->pObjects, callback_data->objectCount })
        {
            // the name has to come from the driver: the validation layer wraps handles, so this handle is not the one that
            // our code has. the driver knows the name only when the object got it before this event
            const std::string_view name = object.pObjectName != nullptr ? std::string_view{ object.pObjectName } : std::string_view{};

            if (binding.bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT)
            {
                log->RecordBind(object.objectType, object.objectHandle, binding.baseAddress, binding.size, name);
            }
            else
            {
                log->RecordUnbind(object.objectType, object.objectHandle, binding.baseAddress, binding.size, name);
            }
        }

        return VK_FALSE;
    }
}
