#include "Semaphore.hpp"
#include "RhiAssert.hpp"
#include "RhiHandle.hpp"
#include "RhiResult.hpp"
#include <cassert>
#include <cstdint>
#include <utility>
#include <vulkan/vulkan_core.h>

namespace rhi
{
#ifdef RHI_SYSTEM_USE_VULKAN
    BinarySemaphore::BinarySemaphore(const DeviceHandle& device) 
        : device{ device }, handle{ BinarySemaphoreHandle{0} }
    {
        VkSemaphoreCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VkSemaphore vkSemaphore = VK_NULL_HANDLE;
        VkResult result = vkCreateSemaphore(device.As<VkDevice>(), &createInfo, nullptr, &vkSemaphore);
        if (result == VK_SUCCESS)
        {
            handle.Set<VkSemaphore>(vkSemaphore);
        }
        else
        {
            handle = BinarySemaphoreHandle{ 0 };
        }
    }

    BinarySemaphore::BinarySemaphore(BinarySemaphore&& other) noexcept
        : device{ other.device }, handle{ std::move(other.handle) }
    {
        other.handle = BinarySemaphoreHandle{ 0 };
        other.device = DeviceHandle{ 0u };
    }

    BinarySemaphore& BinarySemaphore::operator=(BinarySemaphore&& other) noexcept
    {
        if (this != &other)
        {
            // the semaphore this object held goes first, or it leaks
            if (handle.IsValid() && device)
            {
                vkDestroySemaphore(device.As<VkDevice>(), handle.As<VkSemaphore>(), nullptr);
            }

            device = other.device;
            handle = std::move(other.handle);
            other.handle = BinarySemaphoreHandle{ 0 };
            other.device = DeviceHandle{ 0u };
        }
        return *this;
    }

    BinarySemaphore::~BinarySemaphore()
    {
        // a moved-from semaphore has no device and no handle, and has nothing to destroy
        assert((device.IsValid() || !handle.IsValid()) && "Device must be valid when destroying a binary semaphore");

        if (handle.IsValid() && device)
        {
            vkDestroySemaphore(device.As<VkDevice>(), handle.As<VkSemaphore>(), nullptr);
            handle = BinarySemaphoreHandle{ 0 };
        }
    }

    BinarySemaphoreHandle BinarySemaphore::Handle() const noexcept
    {
        return handle;
    }

    TimelineSemaphore::TimelineSemaphore(const DeviceHandle& device) 
        : device{ device }, handle{ TimelineSemaphoreHandle{0} }, currentValue{ 0u }
    {
        VkSemaphoreTypeCreateInfo timelineCreateInfo{};
        timelineCreateInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        timelineCreateInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        timelineCreateInfo.initialValue = currentValue;

        VkSemaphoreCreateInfo createInfo{};
        createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        createInfo.pNext = &timelineCreateInfo;

        VkSemaphore vkSemaphore = VK_NULL_HANDLE;
        VkResult result = vkCreateSemaphore(device.As<VkDevice>(), &createInfo, nullptr, &vkSemaphore);
        if (result == VK_SUCCESS)
        {
            handle.Set<VkSemaphore>(vkSemaphore);
        }
        else
        {
            handle = TimelineSemaphoreHandle{ 0 };
        }
    }

    TimelineSemaphore::TimelineSemaphore(TimelineSemaphore&& other) noexcept
        : device{ other.device }, handle{ std::move(other.handle) }, currentValue{ other.currentValue }
    {
        other.handle = TimelineSemaphoreHandle{ 0 };
        other.device = DeviceHandle{ 0u };
        other.currentValue = 0u;
    }

    TimelineSemaphore& TimelineSemaphore::operator=(TimelineSemaphore&& other) noexcept
    {
        if (this != &other)
        {
            // the semaphore this object held goes first, or it leaks
            if (handle.IsValid() && device)
            {
                vkDestroySemaphore(device.As<VkDevice>(), handle.As<VkSemaphore>(), nullptr);
            }

            device = other.device;
            handle = std::move(other.handle);
            currentValue = other.currentValue;
            other.handle = TimelineSemaphoreHandle{ 0 };
            other.device = DeviceHandle{ 0u };
            other.currentValue = 0u;
        }
        return *this;
    }

    TimelineSemaphore::~TimelineSemaphore()
    {
        // a moved-from semaphore has no device and no handle, and has nothing to destroy
        assert((device.IsValid() || !handle.IsValid()) && "Device must be valid when destroying a timeline semaphore");

        if (handle.IsValid() && device)
        {
            vkDestroySemaphore(device.As<VkDevice>(), handle.As<VkSemaphore>(), nullptr);
            handle = TimelineSemaphoreHandle{ 0 };
            currentValue = 0u;
        }
    }

    TimelineSemaphoreHandle TimelineSemaphore::Handle() const noexcept
    {
        return handle;
    }

    Result TimelineSemaphore::GetValue(uint64_t& value) const noexcept
    {
        VkResult vkResult = vkGetSemaphoreCounterValue(device.As<VkDevice>(), handle.As<VkSemaphore>(), &value);
        if (vkResult == VK_SUCCESS)
        {
            // might want to log if value == currentValue, saying that the value hasn't changed since last checked?
            currentValue = value;
            return Result::Success();
        }
        else
        {
            ReportDeviceLoss(vkResult, "vkGetSemaphoreCounterValue in TimelineSemaphore::GetValue");
            return Result(vkResult);
        }
    }

    Result TimelineSemaphore::SetValue(uint64_t value) noexcept
    {
        VkSemaphoreSignalInfo signalInfo{};
        signalInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signalInfo.semaphore = handle.As<VkSemaphore>();
        signalInfo.value = value;
        VkResult vkResult = vkSignalSemaphore(device.As<VkDevice>(), &signalInfo);
        if (vkResult == VK_SUCCESS)
        {
            currentValue = value;
            return Result::Success();
        }
        else
        {
            return Result(vkResult);
        }
    }

    Result TimelineSemaphore::Increment(uint64_t amount) noexcept
    {
        const uint64_t newValue = currentValue + amount;
        Result result = SetValue(newValue);
        if (result.IsSuccess())
        {
            currentValue = newValue;
            return Result::Success();
        }
        else
        {
            return result;
        }
    }
#endif // RHI_SYSTEM_USE_VULKAN

}
