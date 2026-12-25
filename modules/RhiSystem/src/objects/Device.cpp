#include "Device.hpp"
#include "core/DeviceFaultReporter.hpp"
#include "core/FeatureChain.hpp"
#include "DebugUtilFns.hpp"
#include "RhiSystem.hpp"
#include "Instance.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResult.hpp"
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <set>
#include <algorithm>
#include <format>
#include <functional>
#include <iostream>
#include <thread>
#include <vulkan/vulkan_core.h>

namespace rhi
{
#ifdef RHI_SYSTEM_USE_VULKAN

    // Exceedingly rare to have more than 1 queue per family in the actual hardware anyways, otherwise it's just multiplexing to the actual command processor.
    // Two queues at least gives us some flexibility for parallelism without going overboard.
    constexpr static uint32_t k_MaxQueuesPerFamily = 2u;

    struct DeviceImpl
    {
        // RhiSystem::StartDevice chose the physical device from the needs
        DeviceImpl(const Instance* instance, uint32_t api_version, VkPhysicalDevice physical_device) :
            ParentInstance{ instance },
            ApiVersion{ api_version },
            PhysicalDevice{ physical_device },
            NumGraphicsQueues{ 0u },
            NumComputeQueues{ 0u },
            NumTransferQueues{ 0u },
            NumSparseBindingQueues{ 0u },
            NumVideoEncodeQueues{ 0u }
        {
            RetrievePhysicalDeviceProperties();
            QueryQueueProperties();
        }

        void RetrievePhysicalDeviceProperties()
        {
            Properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            Properties.pNext = nullptr;
            Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            Features.pNext = nullptr;

            // the *2 queries are core from 1.1. A 1.0 instance may only call them through the KHR extension,
            // which we don't require, so it uses the 1.0 queries and leaves both pNext chains empty
            if (ApiVersion >= VK_API_VERSION_1_1)
            {
                vkGetPhysicalDeviceProperties2(PhysicalDevice, &Properties);
                vkGetPhysicalDeviceFeatures2(PhysicalDevice, &Features);
            }
            else
            {
                vkGetPhysicalDeviceProperties(PhysicalDevice, &Properties.properties);
                vkGetPhysicalDeviceFeatures(PhysicalDevice, &Features.features);
            }
            vkGetPhysicalDeviceMemoryProperties(PhysicalDevice, &MemoryProperties);
        }

        void QueryQueueProperties()
        {
            uint32_t queueFamilyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &queueFamilyCount, nullptr);
            QueueFamilyProperties.resize(queueFamilyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(PhysicalDevice, &queueFamilyCount, QueueFamilyProperties.data());

            for (uint32_t i = 0; i < queueFamilyCount; ++i)
            {
                const VkQueueFamilyProperties& props = QueueFamilyProperties[i];

                // Graphics queue (also supports compute and transfer)
                if (props.queueFlags & VK_QUEUE_GRAPHICS_BIT)
                {
                    if (QueueFamilyIndices.Graphics == ~0u)
                    {
                        QueueFamilyIndices.Graphics = i;
                        NumGraphicsQueues = props.queueCount;
                    }
                }

                // Dedicated compute queue (compute but not graphics)
                if ((props.queueFlags & VK_QUEUE_COMPUTE_BIT) && !(props.queueFlags & VK_QUEUE_GRAPHICS_BIT))
                {
                    if (QueueFamilyIndices.Compute == ~0u)
                    {
                        QueueFamilyIndices.Compute = i;
                        NumComputeQueues = props.queueCount;
                    }
                }

                // Dedicated transfer queue (transfer but not graphics or compute)
                if ((props.queueFlags & VK_QUEUE_TRANSFER_BIT) &&
                    !(props.queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
                    !(props.queueFlags & VK_QUEUE_COMPUTE_BIT))
                {
                    if (QueueFamilyIndices.Transfer == ~0u)
                    {
                        QueueFamilyIndices.Transfer = i;
                        NumTransferQueues = props.queueCount;
                    }
                }

                // Sparse binding queue
                if (props.queueFlags & VK_QUEUE_SPARSE_BINDING_BIT)
                {
                    if (QueueFamilyIndices.SparseBinding == ~0u)
                    {
                        QueueFamilyIndices.SparseBinding = i;
                        NumSparseBindingQueues = props.queueCount;
                    }
                }
            }
        }

        // the encode family is chosen only when the needs enabled the extensions, so that a device creates no
        // video queue that nothing asked for
        void FindVideoEncodeFamily(const std::vector<std::string>& enabled_extensions)
        {
            const auto isEnabled = [&enabled_extensions](std::string_view name) noexcept
            {
                return std::ranges::find(enabled_extensions, name) != enabled_extensions.end();
            };

            if (!isEnabled(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) || !isEnabled(VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME) ||
                !isEnabled(VK_KHR_VIDEO_ENCODE_H265_EXTENSION_NAME))
            {
                return;
            }

            const uint32_t familyCount = static_cast<uint32_t>(QueueFamilyProperties.size());
            std::vector<VkQueueFamilyVideoPropertiesKHR> videoProperties(familyCount);
            std::vector<VkQueueFamilyProperties2> properties(familyCount);

            for (uint32_t i = 0; i < familyCount; ++i)
            {
                videoProperties[i] = { .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR };
                properties[i] = { .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, .pNext = &videoProperties[i] };
            }

            uint32_t queriedCount = familyCount;
            vkGetPhysicalDeviceQueueFamilyProperties2(PhysicalDevice, &queriedCount, properties.data());

            for (uint32_t i = 0; i < queriedCount; ++i)
            {
                const bool encodes = (properties[i].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_ENCODE_BIT_KHR) != 0;
                const bool encodesHevc =
                    (videoProperties[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR) != 0;

                if (encodes && encodesHevc)
                {
                    QueueFamilyIndices.VideoEncode = i;
                    return;
                }
            }
        }

        void SetupQueues(VkDevice handle)
        {
            
            // Setup graphics queues
            if (QueueFamilyIndices.Graphics != VK_QUEUE_FAMILY_IGNORED)
            {
                NumGraphicsQueues = std::min(QueueFamilyProperties[QueueFamilyIndices.Graphics].queueCount, k_MaxQueuesPerFamily);
                GraphicsQueues.resize(NumGraphicsQueues);
                
                for (uint32_t i = 0; i < NumGraphicsQueues; ++i)
                {
                    VkQueue queue;
                    vkGetDeviceQueue(handle, QueueFamilyIndices.Graphics, i, &queue);
                    GraphicsQueues[i] = QueueHandle{ reinterpret_cast<uint64_t>(queue) };
                }
            }
            
            // Setup compute queues
            if (QueueFamilyIndices.Compute != VK_QUEUE_FAMILY_IGNORED)
            {
                NumComputeQueues = std::min(QueueFamilyProperties[QueueFamilyIndices.Compute].queueCount, k_MaxQueuesPerFamily);
                ComputeQueues.resize(NumComputeQueues);
                
                for (uint32_t i = 0; i < NumComputeQueues; ++i)
                {
                    VkQueue queue;
                    vkGetDeviceQueue(handle, QueueFamilyIndices.Compute, i, &queue);
                    ComputeQueues[i] = QueueHandle{ reinterpret_cast<uint64_t>(queue) };
                }
            }
            
            // Setup transfer queues  
            if (QueueFamilyIndices.Transfer != VK_QUEUE_FAMILY_IGNORED)
            {
                NumTransferQueues = std::min(QueueFamilyProperties[QueueFamilyIndices.Transfer].queueCount, k_MaxQueuesPerFamily);
                TransferQueues.resize(NumTransferQueues);
                
                for (uint32_t i = 0; i < NumTransferQueues; ++i)
                {
                    VkQueue queue;
                    vkGetDeviceQueue(handle, QueueFamilyIndices.Transfer, i, &queue);
                    TransferQueues[i] = QueueHandle{ reinterpret_cast<uint64_t>(queue) };
                }
            }
            
            // Setup sparse binding queues
            if (QueueFamilyIndices.SparseBinding != VK_QUEUE_FAMILY_IGNORED)
            {
                NumSparseBindingQueues = std::min(QueueFamilyProperties[QueueFamilyIndices.SparseBinding].queueCount, k_MaxQueuesPerFamily);
                SparseBindingQueues.resize(NumSparseBindingQueues);
                
                for (uint32_t i = 0; i < NumSparseBindingQueues; ++i)
                {
                    VkQueue queue;
                    vkGetDeviceQueue(handle, QueueFamilyIndices.SparseBinding, i, &queue);
                    SparseBindingQueues[i] = QueueHandle{ reinterpret_cast<uint64_t>(queue) };
                }
            }

            if (QueueFamilyIndices.VideoEncode != VK_QUEUE_FAMILY_IGNORED)
            {
                NumVideoEncodeQueues = std::min(QueueFamilyProperties[QueueFamilyIndices.VideoEncode].queueCount, k_MaxQueuesPerFamily);
                VideoEncodeQueues.resize(NumVideoEncodeQueues);

                for (uint32_t i = 0; i < NumVideoEncodeQueues; ++i)
                {
                    VkQueue queue;
                    vkGetDeviceQueue(handle, QueueFamilyIndices.VideoEncode, i, &queue);
                    VideoEncodeQueues[i] = QueueHandle{ reinterpret_cast<uint64_t>(queue) };
                }
            }

            std::string queueInfo = std::format("Device queues setup - Graphics: {}, Compute: {}, Transfer: {}, Sparse: {}, VideoEncode: {}",
                                                NumGraphicsQueues, 
                                                NumComputeQueues, 
                                                NumTransferQueues, 
                                                NumSparseBindingQueues,
                                                NumVideoEncodeQueues);

            std::cout << queueInfo << "\n";
        }

        void SetupDebugUtils(VkDevice handle)
        {
            // the extension alone is enough: Nsight and RenderDoc implement the labels themselves, and profiling runs
            // are the ones without validation
            if (!ParentInstance->HasExtension("VK_EXT_debug_utils"))
            {
                return;
            }

            auto checkLoadedPfn = [](const void* ptr, const char* function_name)
            {
                if (ptr == nullptr)
                {
                    std::cerr << std::format("Warning: Debug Utils function {} not loaded.\n", function_name);
                }
            };

            DebugUtilsHandler = {};
            DebugUtilsHandler.vkSetDebugUtilsObjectName = 
                reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(vkGetDeviceProcAddr(handle, "vkSetDebugUtilsObjectNameEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkSetDebugUtilsObjectName), "vkSetDebugUtilsObjectNameEXT");
            DebugUtilsHandler.vkSetDebugUtilsObjectTag =
                reinterpret_cast<PFN_vkSetDebugUtilsObjectTagEXT>(vkGetDeviceProcAddr(handle, "vkSetDebugUtilsObjectTagEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkSetDebugUtilsObjectTag), "vkSetDebugUtilsObjectTagEXT");
            DebugUtilsHandler.vkQueueBeginDebugUtilsLabel = 
                reinterpret_cast<PFN_vkQueueBeginDebugUtilsLabelEXT>(vkGetDeviceProcAddr(handle, "vkQueueBeginDebugUtilsLabelEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkQueueBeginDebugUtilsLabel), "vkQueueBeginDebugUtilsLabelEXT");
            DebugUtilsHandler.vkQueueEndDebugUtilsLabel = 
                reinterpret_cast<PFN_vkQueueEndDebugUtilsLabelEXT>(vkGetDeviceProcAddr(handle, "vkQueueEndDebugUtilsLabelEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkQueueEndDebugUtilsLabel), "vkQueueEndDebugUtilsLabelEXT");
            DebugUtilsHandler.vkCmdBeginDebugUtilsLabel =
                reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(vkGetDeviceProcAddr(handle, "vkCmdBeginDebugUtilsLabelEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkCmdBeginDebugUtilsLabel), "vkCmdBeginDebugUtilsLabelEXT");
            DebugUtilsHandler.vkCmdEndDebugUtilsLabel =
                reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(vkGetDeviceProcAddr(handle, "vkCmdEndDebugUtilsLabelEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkCmdEndDebugUtilsLabel), "vkCmdEndDebugUtilsLabelEXT");
            DebugUtilsHandler.vkCmdInsertDebugUtilsLabel =
                reinterpret_cast<PFN_vkCmdInsertDebugUtilsLabelEXT>(vkGetDeviceProcAddr(handle, "vkCmdInsertDebugUtilsLabelEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkCmdInsertDebugUtilsLabel), "vkCmdInsertDebugUtilsLabelEXT");
            DebugUtilsHandler.vkCreateDebugUtilsMessenger =
                reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(ParentInstance->Handle().As<VkInstance>(), "vkCreateDebugUtilsMessengerEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkCreateDebugUtilsMessenger), "vkCreateDebugUtilsMessengerEXT");
            DebugUtilsHandler.vkDestroyDebugUtilsMessenger =
                reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(ParentInstance->Handle().As<VkInstance>(), "vkDestroyDebugUtilsMessengerEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkDestroyDebugUtilsMessenger), "vkDestroyDebugUtilsMessengerEXT");
            DebugUtilsHandler.vkSubmitDebugUtilsMessage =
                reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(vkGetInstanceProcAddr(ParentInstance->Handle().As<VkInstance>(), "vkSubmitDebugUtilsMessageEXT"));
            checkLoadedPfn(reinterpret_cast<void*>(DebugUtilsHandler.vkSubmitDebugUtilsMessage), "vkSubmitDebugUtilsMessageEXT");
        }

        void SetupFaultReporter(VkDevice handle)
        {
            const DeviceFaultReporter::CreateInfo createInfo
            {
                .Instance = ParentInstance->Handle().As<VkInstance>(),
                .Device = handle,
                .FaultReportsKhr = EnabledFeatures.IsEnabled("VkPhysicalDeviceFaultFeaturesKHR.deviceFault"),
                .FaultInfoExt = EnabledFeatures.IsEnabled("VkPhysicalDeviceFaultFeaturesEXT.deviceFault"),
                .AddressBindings = ParentInstance->HasExtension("VK_EXT_debug_utils") &&
                                   EnabledFeatures.IsEnabled("VkPhysicalDeviceAddressBindingReportFeaturesEXT.reportAddressBinding"),
            };

            FaultReporter = std::make_unique<DeviceFaultReporter>(createInfo);
        }

        const Instance* ParentInstance;
        uint32_t ApiVersion;
        VkPhysicalDevice PhysicalDevice;

        std::vector<QueueHandle> GraphicsQueues;
        std::vector<QueueHandle> ComputeQueues;
        std::vector<QueueHandle> TransferQueues;
        std::vector<QueueHandle> SparseBindingQueues;
        std::vector<QueueHandle> VideoEncodeQueues;

        QueueFamilyIndices QueueFamilyIndices;
        uint32_t NumGraphicsQueues;
        uint32_t NumComputeQueues;
        uint32_t NumTransferQueues;
        uint32_t NumSparseBindingQueues;
        uint32_t NumVideoEncodeQueues;
        
        std::vector<std::string> EnabledExtensions;
        std::vector<std::string> CoreExtensions;
        FeatureChain EnabledFeatures;
        VkDebugUtilsFunctions DebugUtilsHandler;
        std::unique_ptr<DeviceFaultReporter> FaultReporter;

        VkPhysicalDeviceProperties2 Properties;
        VkPhysicalDeviceFeatures2 Features;
        VkPhysicalDeviceMemoryProperties MemoryProperties;
        std::vector<VkQueueFamilyProperties> QueueFamilyProperties;
    };

    Device::Device(const Instance* instance,
                   uint32_t api_version,
                   PhysicalDeviceHandle physical_device,
                   std::span<const char* const> extension_names,
                   std::vector<std::string> core_extensions,
                   FeatureChain&& enabled_features) :
        impl{ std::make_unique<DeviceImpl>(instance, api_version, physical_device.As<VkPhysicalDevice>()) },
        handle{ 0u }
    {
        impl->CoreExtensions = std::move(core_extensions);
        impl->EnabledFeatures = std::move(enabled_features);
        // on failure the handle stays invalid, and RhiSystem::StartDevice reports it
        (void)createLogicalDevice(extension_names, impl->EnabledFeatures.Head());
    }

    Device::~Device()
    {
        if (handle.IsValid())
        {
            impl->FaultReporter->Detach();
            vkDestroyDevice(handle.As<VkDevice>(), nullptr);
        }
    }

    QueueHandle Device::GetGraphicsQueue(uint32_t index) const noexcept
    {
        return impl->GraphicsQueues[index];
    }

    QueueHandle Device::GetComputeQueue(uint32_t index) const noexcept
    {
        return impl->ComputeQueues[index];
    }

    QueueHandle Device::GetTransferQueue(uint32_t index) const noexcept
    {
        return impl->TransferQueues[index];
    }

    QueueHandle Device::GetSparseBindingQueue(uint32_t index) const noexcept
    {
        return impl->SparseBindingQueues[index];
    }

    QueueHandle Device::GetVideoEncodeQueue(uint32_t index) const noexcept
    {
        return impl->VideoEncodeQueues[index];
    }

    QueueHandle Device::GetGeneralQueue() const noexcept
    {
        // Prefer graphics queue as it supports all operations
        if (!impl->GraphicsQueues.empty())
        {
            return impl->GraphicsQueues.front();
        }
        
        // Fallback to compute queue
        if (!impl->ComputeQueues.empty())
        {
            return impl->ComputeQueues.front();
        }

        return QueueHandle{ 0u };
    }

    bool Device::HasExtension(std::string_view extension_name) const noexcept
    {
        // a requested extension that is core in the active version is available without being enabled by name
        return std::find(impl->EnabledExtensions.begin(), impl->EnabledExtensions.end(), extension_name) != impl->EnabledExtensions.end() ||
               std::find(impl->CoreExtensions.begin(), impl->CoreExtensions.end(), extension_name) != impl->CoreExtensions.end();
    }

    bool Device::IsFeatureEnabled(std::string_view feature_name) const noexcept
    {
        return impl->EnabledFeatures.IsEnabled(feature_name);
    }

    void Device::WaitDeviceIdle() const
    {
        vkDeviceWaitIdle(handle.As<VkDevice>());
    }

    const VkDebugUtilsFunctions& Device::GetDebugUtilFns() const noexcept
    {
        return impl->DebugUtilsHandler;
    }

    VkResult Device::SetObjectName(VkObjectType object_type, uint64_t object_handle, const char* name) const
    {
        if constexpr (RHI_SYSTEM_VALIDATION_ENABLED && RHI_SYSTEM_USE_DEBUG_INFO)
        {
            const PFN_vkSetDebugUtilsObjectNameEXT setName = impl->DebugUtilsHandler.vkSetDebugUtilsObjectName;

            if (setName == nullptr)
            {
                return VK_ERROR_FEATURE_NOT_PRESENT;
            }

            std::string objectName{ name };

            if constexpr (RHI_SYSTEM_DEBUG_INFO_THREAD_ID)
            {
                objectName += std::format("_ThreadID:{}", std::this_thread::get_id());
            }

            const VkDebugUtilsObjectNameInfoEXT nameInfo
            {
                .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
                .objectType = object_type,
                .objectHandle = object_handle,
                .pObjectName = objectName.c_str(),
            };

            return setName(handle.As<VkDevice>(), &nameInfo);
        }
        else
        {
            return VK_SUCCESS;
        }
    }

    std::string Device::DescribeDeviceAddress(uint64_t address) const
    {
        return impl->FaultReporter->DescribeAddress(address);
    }

    uint32_t Device::GetMemoryTypeIndex(const uint32_t type_bitfield, const uint32_t property_flags) const
    {
        const VkMemoryPropertyFlags requiredFlags = static_cast<VkMemoryPropertyFlags>(property_flags);
        const VkPhysicalDeviceMemoryProperties& memProps = impl->MemoryProperties;
        const uint32_t numMemoryTypes = memProps.memoryTypeCount;
        uint32_t bitfield = type_bitfield;

        for (uint32_t i = 0; i < numMemoryTypes; ++i)
        {
            if (bitfield & 1)
            {
                if ((memProps.memoryTypes[i].propertyFlags & property_flags) == requiredFlags)
                {
                    return i;
                }
            }
            bitfield >>= 1;
        }
        
        return std::numeric_limits<uint32_t>::max();
    }

    DeviceHandle Device::Handle() const noexcept
    {
        return handle;
    }

    PhysicalDeviceHandle Device::GetPhysicalDevice() const noexcept
    {
        return PhysicalDeviceHandle{ reinterpret_cast<uint64_t>(impl->PhysicalDevice) };
    }

    uint32_t Device::GetGraphicsQueueCount() const noexcept
    {
        return impl->NumGraphicsQueues;
    }

    uint32_t Device::GetComputeQueueCount() const noexcept
    {
        return impl->NumComputeQueues;
    }

    uint32_t Device::GetTransferQueueCount() const noexcept
    {
        return impl->NumTransferQueues;
    }

    uint32_t Device::GetSparseBindingQueueCount() const noexcept
    {
        return impl->NumSparseBindingQueues;
    }

    uint32_t Device::GetVideoEncodeQueueCount() const noexcept
    {
        return impl->NumVideoEncodeQueues;
    }

    const QueueFamilyIndices& Device::GetQueueFamilyIndices() const noexcept
    {
        return impl->QueueFamilyIndices;
    }

    const std::vector<std::string>& Device::GetEnabledExtensions() const noexcept
    {
        return impl->EnabledExtensions;
    }

    VkResult Device::createLogicalDevice(std::span<const char* const> extension_names, const void* feature_chain)
    {
        impl->EnabledExtensions.assign(extension_names.begin(), extension_names.end());
        impl->FindVideoEncodeFamily(impl->EnabledExtensions);

        const QueueFamilyIndices& queueIndices = impl->QueueFamilyIndices;

        // Collect unique queue families
        std::set<uint32_t> uniqueQueueFamilies = 
        {
            queueIndices.Graphics,
            queueIndices.Compute,
            queueIndices.Transfer,
            queueIndices.SparseBinding,
            queueIndices.VideoEncode
        };
        
        // Create queue create info for each unique family
        std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
        std::vector<std::vector<float>> queuePrioritiesStorage;

        const std::vector<VkQueueFamilyProperties>& queueProps = impl->QueueFamilyProperties;

        for (uint32_t queueFamily : uniqueQueueFamilies)
        {
            if (queueFamily == VK_QUEUE_FAMILY_IGNORED)
            {
                continue;
            }
            
            const uint32_t queueCount = std::min(queueProps[queueFamily].queueCount, k_MaxQueuesPerFamily);
            
            queuePrioritiesStorage.emplace_back(queueCount, 1.0f);
            
            VkDeviceQueueCreateInfo queueCreateInfo = 
            {
                VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                nullptr,
                0,
                queueFamily,
                queueCount,
                queuePrioritiesStorage.back().data()
            };
            
            queueCreateInfos.push_back(queueCreateInfo);
        }
        
        const auto* deviceFeatures = static_cast<const VkPhysicalDeviceFeatures2*>(feature_chain);

        VkDeviceCreateInfo createInfo = 
        {
            VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
            deviceFeatures, // pNext chain for extended features
            0,
            static_cast<uint32_t>(queueCreateInfos.size()),
            queueCreateInfos.data(),
            0, // Layer count (deprecated at device level)
            nullptr, // Layer names (deprecated at device level)
            static_cast<uint32_t>(extension_names.size()),
            extension_names.data(),
            nullptr
        };

        // a 1.0 device can't take VkPhysicalDeviceFeatures2 in pNext, so it gets the 1.0 features directly
        if (impl->ApiVersion < VK_API_VERSION_1_1)
        {
            createInfo.pNext = nullptr;
            createInfo.pEnabledFeatures = &deviceFeatures->features;
        }
        
        const VkPhysicalDevice pDevice = impl->PhysicalDevice;
        VkDevice resultHandle = VK_NULL_HANDLE;
        const VkResult result = vkCreateDevice(pDevice, &createInfo, nullptr, &resultHandle);

        if (result != VK_SUCCESS)
        {
            return result;
        }

        handle.Set<VkDevice>(resultHandle);
        impl->SetupQueues(handle.As<VkDevice>());
        impl->SetupDebugUtils(handle.As<VkDevice>());
        impl->SetupFaultReporter(handle.As<VkDevice>());

        return result;
    }

#endif // RHI_SYSTEM_USE_VULKAN

}
