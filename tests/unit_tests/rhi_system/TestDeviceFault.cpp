#include "Device.hpp"
#include "DeviceAddressLog.hpp"
#include "DeviceFaultReporter.hpp"
#include "RhiAssert.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "StartTestRhi.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <vulkan/vulkan_core.h>

using rhi::DeviceAddressLog;

namespace
{
    constexpr int32_t k_LogCapacity = 256;
    constexpr uint64_t k_Handle = 0xABCu;
    constexpr uint64_t k_Base = 0x10000u;
    constexpr uint64_t k_Size = 0x1000u;

    constexpr rhi::DeviceNeed k_FaultExtensions[]
    {
        rhi::DeviceNeed{ .Name = "VK_KHR_device_fault", .Level = rhi::DeviceNeedLevel::Wanted },
        rhi::DeviceNeed{ .Name = "VK_EXT_device_fault", .Level = rhi::DeviceNeedLevel::Wanted },
        rhi::DeviceNeed{ .Name = "VK_EXT_device_address_binding_report", .Level = rhi::DeviceNeedLevel::Wanted },
    };

    constexpr std::string_view k_AllFaultExtensionNames[]
    {
        "VK_KHR_device_fault",
        "VK_EXT_device_fault",
        "VK_EXT_device_address_binding_report",
    };

    [[nodiscard]] bool Has(const std::string& text, std::string_view part);
    [[nodiscard]] rhi::RhiSystemResult StartFaultRhi(rhi::RhiSystem& system, std::span<const std::string_view> declined);
    /** A named buffer with a device address, in its own memory. */
    struct AddressedBuffer
    {
        VkBuffer Buffer{ VK_NULL_HANDLE };
        VkDeviceMemory Memory{ VK_NULL_HANDLE };
        uint64_t Address{ 0u };
    };
    [[nodiscard]] AddressedBuffer MakeAddressedBuffer(const rhi::Device& device, const char* name);
    void FreeAddressedBuffer(const rhi::Device& device, const AddressedBuffer& buffer);
}

TEST(DeviceAddressLog, AnAddressLeadsToItsObjectOnly)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base, k_Size, "First");
    log.RecordBind(VK_OBJECT_TYPE_IMAGE, k_Handle + 1u, k_Base + k_Size, k_Size, "Second");

    const std::string first = log.Describe(k_Base + k_Size - 1u, k_Base + k_Size - 1u);
    const std::string second = log.Describe(k_Base + k_Size, k_Base + k_Size);

    EXPECT_TRUE(Has(first, "First")) << first;
    EXPECT_TRUE(Has(first, "live")) << first;
    EXPECT_FALSE(Has(first, "Second")) << first;
    EXPECT_TRUE(Has(second, "Second")) << second;
    EXPECT_FALSE(Has(second, "First")) << second;
}

TEST(DeviceAddressLog, ABindThatIsReportedTwiceIsOneRange)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_DEVICE_MEMORY, k_Handle, k_Base, k_Size, "");
    log.RecordBind(VK_OBJECT_TYPE_DEVICE_MEMORY, k_Handle, k_Base, k_Size, "");

    const std::string text = log.Describe(k_Base, k_Base);

    EXPECT_EQ(text.find("DEVICE_MEMORY"), text.rfind("DEVICE_MEMORY")) << text;
}

TEST(DeviceAddressLog, AFreedObjectKeepsItsNameAndAReusedHandleDoesNotGetIt)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base, k_Size, "");
    // the driver had no name at the bind, and has one now
    log.RecordUnbind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base, k_Size, "OldBuffer");
    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base + 4u * k_Size, k_Size, "");

    const std::string freed = log.Describe(k_Base, k_Base);
    const std::string reused = log.Describe(k_Base + 4u * k_Size, k_Base + 4u * k_Size);

    EXPECT_TRUE(Has(freed, "OldBuffer")) << freed;
    EXPECT_TRUE(Has(freed, "FREED")) << freed;
    EXPECT_TRUE(Has(reused, "unnamed")) << reused;
    EXPECT_TRUE(Has(reused, "live")) << reused;
}

TEST(DeviceAddressLog, LiveObjectsComeBeforeFreedOnes)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, 1u, k_Base, k_Size, "LiveOne");
    log.RecordBind(VK_OBJECT_TYPE_BUFFER, 2u, k_Base, k_Size, "FreedOne");
    log.RecordUnbind(VK_OBJECT_TYPE_BUFFER, 2u, k_Base, k_Size, "");

    const std::string text = log.Describe(k_Base, k_Base);

    ASSERT_TRUE(Has(text, "LiveOne") && Has(text, "FreedOne")) << text;
    EXPECT_LT(text.find("LiveOne"), text.find("FreedOne")) << text;
}

TEST(DeviceAddressLog, AnAddressInNoObjectNamesTheNearestOnes)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, 1u, k_Base, k_Size, "Below");
    log.RecordBind(VK_OBJECT_TYPE_BUFFER, 2u, k_Base + 8u * k_Size, k_Size, "Above");

    const std::string text = log.Describe(k_Base + k_Size + 15u, k_Base + k_Size + 15u);

    EXPECT_TRUE(Has(text, "16 bytes past the end")) << text;
    EXPECT_TRUE(Has(text, "Below")) << text;
    EXPECT_TRUE(Has(text, "Above")) << text;
}

TEST(DeviceAddressLog, AFullLogKeepsTheNewestEventsAndSaysSo)
{
    DeviceAddressLog log(4);

    for (uint64_t i = 0u; i < 6u; ++i)
    {
        log.RecordBind(VK_OBJECT_TYPE_BUFFER, i + 1u, k_Base + i * k_Size, k_Size, "");
    }

    const std::string oldest = log.Describe(k_Base, k_Base);
    const std::string newest = log.Describe(k_Base + 5u * k_Size, k_Base + 5u * k_Size);

    EXPECT_TRUE(Has(oldest, "no recorded object")) << oldest;
    EXPECT_TRUE(Has(oldest, "oldest 2 address events")) << oldest;
    EXPECT_TRUE(Has(newest, "handle 0x6")) << newest;
}

TEST(DeviceAddressLog, FourThreadsRecordAtOnce)
{
    constexpr uint64_t k_ThreadCount = 4u;
    constexpr uint64_t k_BindsPerThread = 2000u;
    DeviceAddressLog log(static_cast<int32_t>(k_ThreadCount * k_BindsPerThread));
    std::vector<std::jthread> threads;

    for (uint64_t thread = 0u; thread < k_ThreadCount; ++thread)
    {
        const auto recordBinds = [&log, thread]()
        {
            for (uint64_t i = 0u; i < k_BindsPerThread; ++i)
            {
                const uint64_t id = thread * k_BindsPerThread + i;

                log.RecordBind(VK_OBJECT_TYPE_BUFFER, id + 1u, k_Base + id * k_Size, k_Size, std::format("Buffer_{}_", id));
            }
        };

        threads.emplace_back(recordBinds);
    }

    threads.clear();

    // a prime step, so that the samples come from every thread
    for (uint64_t id = 0u; id < k_ThreadCount * k_BindsPerThread; id += 397u)
    {
        const std::string text = log.Describe(k_Base + id * k_Size, k_Base + id * k_Size);

        ASSERT_TRUE(Has(text, std::format("Buffer_{}_", id))) << text;
    }
}

TEST(DeviceFault, TheKhrTextHasTheBlockAndTheResource)
{
    DeviceAddressLog log(k_LogCapacity);

    // the object starts past the reported address, but inside the block that the precision allows
    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base + 0x800u, 0x100u, "TileHeights");

    VkDeviceFaultInfoKHR fault{ .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR };

    fault.flags = VK_DEVICE_FAULT_FLAG_DEVICE_LOST_KHR | VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR;
    fault.faultAddressInfo = { VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_KHR, k_Base + 0x10u, 0x1000u };

    const std::string text = rhi::FormatDeviceFault(fault, &log);

    EXPECT_TRUE(Has(text, "DeviceLost | MemoryAddress")) << text;
    EXPECT_TRUE(Has(text, "0x10000 to 0x10fff (invalid write)")) << text;
    EXPECT_TRUE(Has(text, "TileHeights")) << text;
    EXPECT_FALSE(Has(text, "Instruction address")) << text;
    EXPECT_FALSE(Has(rhi::FormatDeviceFault(fault, nullptr), "TileHeights"));
}

// the values are from a real fault on an RTX 4080: the driver wrote the instruction pointer into both fields
TEST(DeviceFault, AnInstructionPointerIsNotLookedUpAsAResource)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base, k_Size, "Unrelated");

    VkDeviceFaultInfoKHR fault{ .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_KHR };

    fault.flags = VK_DEVICE_FAULT_FLAG_MEMORY_ADDRESS_KHR | VK_DEVICE_FAULT_FLAG_INSTRUCTION_ADDRESS_KHR;
    fault.faultAddressInfo = { VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR, 0x20000b970u, 0x10u };
    fault.instructionAddressInfo = { VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR, 0x20000b970u, 1u };

    const std::string text = rhi::FormatDeviceFault(fault, &log);

    EXPECT_TRUE(Has(text, "Instruction address: 0x20000b970")) << text;
    EXPECT_FALSE(Has(text, "Fault address")) << text;
    EXPECT_FALSE(Has(text, "Unrelated")) << text;
}

TEST(DeviceFault, TheExtTextHasEveryAddressAndVendorEntry)
{
    DeviceAddressLog log(k_LogCapacity);

    log.RecordBind(VK_OBJECT_TYPE_BUFFER, k_Handle, k_Base, k_Size, "TileHeights");

    std::array<VkDeviceFaultAddressInfoKHR, 2> addresses
    {
        VkDeviceFaultAddressInfoKHR{ VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_KHR, k_Base, 1u },
        VkDeviceFaultAddressInfoKHR{ VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_KHR, 0x77u, 1u },
    };
    VkDeviceFaultVendorInfoKHR vendor{ "vendor text", 0x12u, 0x34u };
    const VkDeviceFaultCountsEXT counts{ VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT, nullptr, 2u, 1u, 0u };
    const VkDeviceFaultInfoEXT fault{ VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, nullptr, "page fault", addresses.data(), &vendor, nullptr };
    const std::string text = rhi::FormatDeviceFault(counts, fault, &log);

    EXPECT_TRUE(Has(text, "page fault")) << text;
    EXPECT_TRUE(Has(text, "TileHeights")) << text;
    EXPECT_TRUE(Has(text, "Instruction address: 0x77 to 0x77")) << text;
    EXPECT_TRUE(Has(text, "vendor text (code 0x12, data 0x34)")) << text;

    const VkDeviceFaultInfoEXT undescribed{ VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, nullptr, "", addresses.data(), &vendor, nullptr };

    EXPECT_FALSE(Has(rhi::FormatDeviceFault(counts, undescribed, &log), "Description"));
}

TEST(DeviceFault, TheDriverReportsABufferItsNameAndItsFree)
{
    rhi::RhiSystem system;
    const rhi::RhiSystemResult started = StartFaultRhi(system, {});

    ASSERT_TRUE(started.Succeeded()) << started.Subject << ": " << started.Detail;

    const rhi::Device& device = *system.GetDevice();

    if (!device.HasExtension("VK_EXT_device_address_binding_report"))
    {
        GTEST_SKIP() << "this device has no VK_EXT_device_address_binding_report";
    }

    const AddressedBuffer buffer = MakeAddressedBuffer(device, "FaultTestBuffer");

    ASSERT_NE(buffer.Address, 0u);

    const std::string live = device.DescribeDeviceAddress(buffer.Address + 128u);

    EXPECT_TRUE(Has(live, "'FaultTestBuffer")) << live;
    EXPECT_TRUE(Has(live, "live")) << live;

    FreeAddressedBuffer(device, buffer);

    const std::string freed = device.DescribeDeviceAddress(buffer.Address + 128u);

    EXPECT_TRUE(Has(freed, "'FaultTestBuffer")) << freed;
    EXPECT_TRUE(Has(freed, "FREED")) << freed;
}

TEST(DeviceFault, ALossIsReportedOnceAndOtherResultsNever)
{
    rhi::RhiSystem system;
    const rhi::RhiSystemResult started = StartFaultRhi(system, {});

    ASSERT_TRUE(started.Succeeded()) << started.Subject << ": " << started.Detail;

    if (!system.GetDevice()->HasExtension("VK_KHR_device_fault"))
    {
        // the EXT query is invalid on a device that is not lost, and this one is healthy
        GTEST_SKIP() << "this device has no VK_KHR_device_fault";
    }

    ::testing::internal::CaptureStderr();
    rhi::ReportDeviceLoss(rhi::Result::Success(), "a success");
    rhi::ReportDeviceLoss(rhi::Result(rhi::Result::Code::Timeout), "a timeout");

    const std::string none = ::testing::internal::GetCapturedStderr();

    ::testing::internal::CaptureStderr();
    rhi::ReportDeviceLoss(rhi::Result(rhi::Result::Code::DeviceLost), "the first call");
    rhi::ReportDeviceLoss(rhi::Result(rhi::Result::Code::DeviceLost), "the second call");

    const std::string once = ::testing::internal::GetCapturedStderr();

    EXPECT_TRUE(none.empty()) << none;
    EXPECT_TRUE(Has(once, "[device fault]")) << once;
    EXPECT_TRUE(Has(once, "the first call")) << once;
    EXPECT_FALSE(Has(once, "the second call")) << once;

    // the device is gone, so a late caller must not reach it
    system.Destroy();
    ::testing::internal::CaptureStderr();
    rhi::ReportDeviceLoss(rhi::Result(rhi::Result::Code::DeviceLost), "after the destroy");

    EXPECT_FALSE(Has(::testing::internal::GetCapturedStderr(), "[device fault]"));
}

TEST(DeviceFault, ADeviceWithoutTheExtensionsReportsNothing)
{
    rhi::RhiSystem system;
    const rhi::RhiSystemResult started = StartFaultRhi(system, k_AllFaultExtensionNames);

    ASSERT_TRUE(started.Succeeded()) << started.Subject << ": " << started.Detail;

    const rhi::Device& device = *system.GetDevice();

    for (const std::string_view name : k_AllFaultExtensionNames)
    {
        EXPECT_FALSE(device.HasExtension(name)) << name;
    }

    const AddressedBuffer buffer = MakeAddressedBuffer(device, "FaultTestBuffer");

    EXPECT_NE(buffer.Address, 0u);
    EXPECT_TRUE(device.DescribeDeviceAddress(buffer.Address).empty());
    FreeAddressedBuffer(device, buffer);

    ::testing::internal::CaptureStderr();
    rhi::ReportDeviceLoss(rhi::Result(rhi::Result::Code::DeviceLost), "no extension");

    EXPECT_TRUE(::testing::internal::GetCapturedStderr().empty());
}

namespace
{
    bool Has(const std::string& text, std::string_view part)
    {
        return text.contains(part);
    }

    rhi::RhiSystemResult StartFaultRhi(rhi::RhiSystem& system, std::span<const std::string_view> declined)
    {
        const test_rhi::Needs needs{ .DeviceExtensions = k_FaultExtensions, .Declined = declined };

        return test_rhi::StartTestRhi(system, "DeviceFaultTests", rhi::ApiVersion::Latest, rhi::ValidationLayers::Full, needs);
    }

    AddressedBuffer MakeAddressedBuffer(const rhi::Device& device, const char* name)
    {
        const VkDevice vkDevice = device.Handle().As<VkDevice>();
        const VkBufferCreateInfo bufferInfo
        {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = 65536u,
            .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        };
        AddressedBuffer result;

        EXPECT_EQ(vkCreateBuffer(vkDevice, &bufferInfo, nullptr, &result.Buffer), VK_SUCCESS);
        EXPECT_EQ(device.SetObjectName(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(result.Buffer), name), VK_SUCCESS);

        VkMemoryRequirements requirements{};

        vkGetBufferMemoryRequirements(vkDevice, result.Buffer, &requirements);

        const VkMemoryAllocateFlagsInfo flagsInfo
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
            .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
        };
        const VkMemoryAllocateInfo allocateInfo
        {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .pNext = &flagsInfo,
            .allocationSize = requirements.size,
            .memoryTypeIndex = device.GetMemoryTypeIndex(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };

        EXPECT_EQ(vkAllocateMemory(vkDevice, &allocateInfo, nullptr, &result.Memory), VK_SUCCESS);
        EXPECT_EQ(vkBindBufferMemory(vkDevice, result.Buffer, result.Memory, 0u), VK_SUCCESS);

        const VkBufferDeviceAddressInfo addressInfo{ .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = result.Buffer };

        result.Address = vkGetBufferDeviceAddress(vkDevice, &addressInfo);
        return result;
    }

    void FreeAddressedBuffer(const rhi::Device& device, const AddressedBuffer& buffer)
    {
        const VkDevice vkDevice = device.Handle().As<VkDevice>();

        vkDestroyBuffer(vkDevice, buffer.Buffer, nullptr);
        vkFreeMemory(vkDevice, buffer.Memory, nullptr);
    }
}
