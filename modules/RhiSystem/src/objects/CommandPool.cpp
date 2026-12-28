#include "CommandPool.hpp"
#include "RhiHandle.hpp"
#include "RhiResult.hpp"
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>

#ifdef RHI_SYSTEM_USE_VULKAN
    #include <vulkan/vulkan_core.h>
    #include <vector>
#endif

namespace rhi
{
    struct CommandPoolImpl
    {
        DeviceHandle Device;
        CommandPoolImpl(const DeviceHandle& device, uint32_t queue_family_index) noexcept : Device{ device }, QueueFamilyIndex{ queue_family_index }
        {
            GetTrimFunction();
        }
#ifdef RHI_SYSTEM_USE_VULKAN
        uint32_t QueueFamilyIndex;
        std::vector<VkCommandBuffer> AllocatedBuffers; 
        PFN_vkTrimCommandPoolKHR VkTrimCommandPool = nullptr;
#endif
        void GetTrimFunction()
        {
#ifdef RHI_SYSTEM_USE_VULKAN
            if (!VkTrimCommandPool)
            {
                VkTrimCommandPool = reinterpret_cast<PFN_vkTrimCommandPoolKHR>(vkGetDeviceProcAddr(Device.As<VkDevice>(), "vkTrimCommandPoolKHR"));
            }
#endif
        }

        Result AllocateCommandBuffers(const CommandPoolHandle& handle, uint32_t count)
        {
#ifdef RHI_SYSTEM_USE_VULKAN
            // For simplicity, this implementation assumes all command buffers are freed together with the pool.
            // More complex tracking would be needed for individual frees.
            assert(AllocatedBuffers.empty()); 
            VkCommandBufferAllocateInfo allocInfo{};
            allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocInfo.commandPool = handle.As<VkCommandPool>();
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = count;
            
            std::vector<VkCommandBuffer> newBuffers(count);
            VkResult result = vkAllocateCommandBuffers(Device.As<VkDevice>(), &allocInfo, newBuffers.data());
            
            if (result == VK_SUCCESS)
            {
                AllocatedBuffers.insert(AllocatedBuffers.end(), newBuffers.begin(), newBuffers.end());
            }
            
            return Result(result);
#endif
        }

    };

    CommandPool::CommandPool(const DeviceHandle& device, Type pool_type, uint32_t queue_family_index)
        : device{ device }, poolType{ pool_type }, impl{ std::make_unique<CommandPoolImpl>(device, queue_family_index) }
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.queueFamilyIndex = queue_family_index;
        // Only use transient bit, we reset the pool each frame and don't need individual buffer resets
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        
        VkCommandPool vkPool = VK_NULL_HANDLE;
        VkResult result = vkCreateCommandPool(device.As<VkDevice>(), &poolInfo, nullptr, &vkPool);
        if (result == VK_SUCCESS)
        {
            handle = CommandPoolHandle{ reinterpret_cast<uint64_t>(vkPool) };
        }
#endif
    }

    CommandPool::~CommandPool()
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        if (handle.IsValid())
        {
            // Free all allocated command buffers
            if (!impl->AllocatedBuffers.empty())
            {
                vkFreeCommandBuffers(device.As<VkDevice>(), handle.As<VkCommandPool>(), 
                    static_cast<uint32_t>(impl->AllocatedBuffers.size()), impl->AllocatedBuffers.data());
            }
            vkDestroyCommandPool(device.As<VkDevice>(), handle.As<VkCommandPool>(), nullptr);
        }
#endif
    }

    CommandPool::CommandPool(CommandPool&& other) noexcept
        : device{ other.device }, 
          handle{ std::move(other.handle) },
          poolType{ other.poolType },
          impl{ std::move(other.impl) }
    {
        other.handle = CommandPoolHandle{};
    }

    CommandPool& CommandPool::operator=(CommandPool&& other) noexcept
    {
        if (this != &other)
        {
            device = other.device;
            handle = std::move(other.handle);
            poolType = other.poolType;
            impl = std::move(other.impl);
            
            other.handle = CommandPoolHandle{};
        }
        return *this;
    }

    CommandPoolHandle CommandPool::Handle() const noexcept
    {
        return handle;
    }

    CommandPool::Type CommandPool::GetType() const noexcept
    {
        return poolType;
    }

    CommandBufferHandle CommandPool::GetCommandBuffer(uint32_t idx) const noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        if (idx < impl->AllocatedBuffers.size())
        {
            return CommandBufferHandle{ reinterpret_cast<uint64_t>(impl->AllocatedBuffers[idx]) };
        }
        return CommandBufferHandle{};
#endif
    }

    Result CommandPool::Reset() noexcept
    {
#ifdef RHI_SYSTEM_USE_VULKAN
        // We don't reuse individual command buffers, and don't need the resources at this point.
        // Also means more parity with dx12 behavior.
        VkCommandPoolResetFlags resetFlags = VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT;
        VkResult result = vkResetCommandPool(device.As<VkDevice>(), handle.As<VkCommandPool>(), resetFlags);
        return Result(result);
#endif
    }

    // Helper method to allocate command buffers (similar to Vulkan's vkAllocateCommandBuffers)
    Result CommandPool::AllocateCommandBuffers(uint32_t count) noexcept
    {
        return impl->AllocateCommandBuffers(handle, count);
    }

}
