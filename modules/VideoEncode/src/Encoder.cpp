#include "Encoder.hpp"
#include "BitstreamSink.hpp"
#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "GpuTimers.hpp"
#include "EncoderConfig.hpp"
#include "HevcParameters.hpp"
#include "ImageDataFormats.hpp"
#include "Instance.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextVideo.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "Semaphore.hpp"
#include "VideoEncodeError.hpp"
#include "VideoFunctions.hpp"
// not 100% we need these but it makes clang whine less
#include "vk_video/vulkan_video_codec_h265std.h"
#include "vk_video/vulkan_video_codec_h265std_encode.h"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace video
{
    namespace
    {
        constexpr uint64_t k_ResourceTimeoutNs = 10'000'000'000ull;
        constexpr uint64_t k_RingWaitTimeoutNs = 10'000'000'000ull;
        // the GPU may still hold frames when the encoder is destroyed; past this the device is lost or hung
        constexpr uint64_t k_ShutdownTimeoutNs = 30'000'000'000ull;
        // room for the NAL headers of a frame whose payload is near the raw size
        constexpr int64_t k_BitstreamHeadroomBytes = static_cast<const int64_t>(64 * 1024);
        constexpr uint32_t k_VirtualBufferMs = 1000u;
        constexpr uint32_t k_InitialVirtualBufferMs = 500u;
        constexpr int32_t k_MaxReferenceSlots = 2;
        constexpr VkFormat k_Nv12Format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

        using ResourceFuture = rhi::ResourceFuture<GraphicsResource>;

        // baselines that the per-frame structs copy: the sType set, and the fields that never change
        constexpr VkVideoEncodeH265DpbSlotInfoKHR k_DpbSlotInfo
        {
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR,
        };

        constexpr VkVideoReferenceSlotInfoKHR k_ReferenceSlot
        {
            VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
        };

        constexpr VkSemaphoreSubmitInfo k_SemaphoreSubmit
        {
            VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        };

        constexpr VkDependencyInfo k_Dependency
        {
            VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        };

        // every image that the encoder uses has one mip and one layer, and no queue family transfer
        constexpr VkImageMemoryBarrier2 k_ImageBarrier
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0u, 1u, 0u, 1u },
        };
    }

    /** One HEVC Main, 4:2:0, 8-bit profile, in a profile list. The pointers refer to the other members,
     *  and the object lives inside the heap-allocated EncoderImpl, so they stay valid. */
    struct HevcProfile
    {
        VkVideoEncodeH265ProfileInfoKHR H265{};
        VkVideoProfileInfoKHR Profile{};
        VkVideoProfileListInfoKHR List{};
    };

    struct FrameSlot
    {
        // one pool per slot, with one command buffer, reset before each recording: the RhiSystem
        // pools have no per-buffer reset
        std::optional<rhi::CommandPool> Pool;
        GraphicsResource SourceImage;
        GraphicsResource SourceView;
        GraphicsResource Bitstream;
        std::span<const std::byte> BitstreamData;
        // the encode timeline value of the slot's last encode, and 0 before the first
        uint64_t EncodeValue{ 0u };
        // the frame that waits for Collect, or -1
        int64_t PendingFrame{ -1 };
        FrameKind Kind{ FrameKind::Invalid };
    };

    struct DpbSlot
    {
        GraphicsResource Image;
        GraphicsResource View;
        bool Initialized{ false };
        StdVideoEncodeH265ReferenceInfo Reference{};
    };

    /** The rate control state. It is set at the session's reset and named again by every later coding
     *  scope, so it lives as long as the encoder. */
    struct RateControlState
    {
        VkVideoEncodeRateControlLayerInfoKHR Layer{};
        VkVideoEncodeH265RateControlInfoKHR H265{};
        VkVideoEncodeRateControlInfoKHR Info{};
        VkVideoEncodeQualityLevelInfoKHR Quality{};
    };

    struct EncoderImpl
    {
        EncoderConfig Config{};
        EncoderInfo Info{};
        EncoderStatistics Statistics{};
        detail::HevcCapabilities Capabilities{};
        detail::HevcChoices Choices{};
        detail::VideoFunctions Functions{};
        HevcProfile Profile{};
        RateControlState RateControl{};

        ResourceContext* Resources{ nullptr };
        BitstreamSink* Sink{ nullptr };
        const rhi::Device* RhiDevice{ nullptr };
        rhi::DeviceHandle DeviceHandle;
        VkDevice Device{ VK_NULL_HANDLE };
        VkPhysicalDevice PhysicalDevice{ VK_NULL_HANDLE };
        VkQueue Queue{ VK_NULL_HANDLE };
        uint32_t QueueFamily{ 0u };

        VkVideoSessionKHR Session{ VK_NULL_HANDLE };
        std::vector<VkDeviceMemory> SessionMemory;
        VkVideoSessionParametersKHR Parameters{ VK_NULL_HANDLE };
        VkQueryPool FeedbackQueries{ VK_NULL_HANDLE };
        // one block per frame slot, one scope around each frame's commands; compiled out of Release
        std::optional<rhi::GpuTimers> Timers;
        std::unique_ptr<rhi::TimelineSemaphore> Timeline;

        std::vector<FrameSlot> Frames;
        std::array<DpbSlot, k_MaxReferenceSlots> Dpb{};
        int32_t DpbCount{ 0 };

        int64_t SubmittedFrames{ 0 };
        int64_t CollectedFrames{ 0 };
        uint64_t LastValue{ 0u };
        bool SessionReset{ false };
    };

    namespace
    {
        [[nodiscard]] EncodeError CheckDevice(EncoderImpl& impl,
                                              rhi::RhiSystem& rhi_system,
                                              const EncoderConfig& config);
        void FillProfile(HevcProfile& profile) noexcept;
        [[nodiscard]] EncodeError QueryCapabilities(EncoderImpl& impl);
        [[nodiscard]] EncodeError CheckFormats(EncoderImpl& impl, const rhi::Device& device);
        [[nodiscard]] bool HasNv12For(EncoderImpl& impl, VkImageUsageFlags usage);
        void FillInfo(EncoderImpl& impl) noexcept;
        void FillRateControl(EncoderImpl& impl) noexcept;
        [[nodiscard]] EncodeError CreateSession(EncoderImpl& impl);
        [[nodiscard]] EncodeError BindSessionMemory(EncoderImpl& impl);
        [[nodiscard]] int32_t FindMemoryType(VkPhysicalDevice physical_device, uint32_t type_bits) noexcept;
        [[nodiscard]] EncodeError CreateParameters(EncoderImpl& impl);
        [[nodiscard]] EncodeError WriteParameterSets(EncoderImpl& impl);
        [[nodiscard]] EncodeError CreateResources(EncoderImpl& impl);
        [[nodiscard]] EncodeResult<GraphicsResource> WaitForResource(ResourceContext& resources,
                                                                     ResourceFuture& future,
                                                                     std::string_view what);
        [[nodiscard]] EncodeResult<GraphicsResource> CreateNv12Image(EncoderImpl& impl,
                                                                     ImageUsageBits usage,
                                                                     std::string_view name);
        [[nodiscard]] EncodeResult<GraphicsResource> CreateNv12View(EncoderImpl& impl,
                                                                    GraphicsResource image,
                                                                    ImageUsageBits usage);
        [[nodiscard]] EncodeError CreateBitstream(EncoderImpl& impl, FrameSlot& frame, int32_t index);
        [[nodiscard]] EncodeError CreateCommands(EncoderImpl& impl);
        void DestroyAll(EncoderImpl& impl) noexcept;
        void DestroyResource(ResourceContext& resources, GraphicsResource resource) noexcept;

        [[nodiscard]] EncodeError WaitForValue(const EncoderImpl& impl,
                                               uint64_t value,
                                               uint64_t timeout_ns) noexcept;
        [[nodiscard]] uint64_t CompletedValue(const EncoderImpl& impl) noexcept;
        [[nodiscard]] EncodeError CollectFrame(EncoderImpl& impl, FrameSlot& frame);
        [[nodiscard]] EncodeError RecordFrame(EncoderImpl& impl,
                                              FrameSlot& frame,
                                              const detail::FramePlan& plan,
                                              uint64_t signal_value);
        void RecordEntryBarriers(EncoderImpl& impl,
                                 VkCommandBuffer commands,
                                 const FrameSlot& frame,
                                 const detail::FramePlan& plan);
        void RecordEncode(EncoderImpl& impl,
                          VkCommandBuffer commands,
                          const FrameSlot& frame,
                          const detail::FramePlan& plan,
                          int32_t frame_slot);
        [[nodiscard]] VkVideoPictureResourceInfoKHR PictureOf(const EncoderImpl& impl,
                                                              GraphicsResource view) noexcept;
        [[nodiscard]] EncodeError SubmitCommands(EncoderImpl& impl,
                                                 VkCommandBuffer commands,
                                                 const rhi::GpuWait& ready,
                                                 uint64_t signal_value);
        [[nodiscard]] FrameKind KindOf(const detail::FramePlan& plan) noexcept;
    }

    EncodeResult<std::unique_ptr<Encoder>> Encoder::Create(rhi::RhiSystem& rhi_system,
                                                           ResourceContext& resources,
                                                           const EncoderConfig& config,
                                                           BitstreamSink& sink)
    {
        std::unique_ptr<EncoderImpl> impl = std::make_unique<EncoderImpl>();
        impl->Config = config;
        impl->Resources = &resources;
        impl->Sink = &sink;

        const EncodeError deviceError = CheckDevice(*impl, rhi_system, config);

        if (deviceError != EncodeError::Success)
        {
            return std::unexpected(deviceError);
        }

        FillProfile(impl->Profile);

        const EncodeError capabilityError = QueryCapabilities(*impl);

        if (capabilityError != EncodeError::Success)
        {
            return std::unexpected(capabilityError);
        }

        EncodeResult<detail::HevcChoices> choices = detail::ChooseHevcParameters(config, impl->Capabilities);

        if (!choices.has_value())
        {
            return std::unexpected(choices.error());
        }

        impl->Choices = *choices;
        impl->DpbCount = impl->Choices.DpbSlots;

        const EncodeError formatError = CheckFormats(*impl, *rhi_system.GetDevice());

        if (formatError != EncodeError::Success)
        {
            return std::unexpected(formatError);
        }

        FillInfo(*impl);
        FillRateControl(*impl);

        // from here every failure returns through the encoder's destructor, which frees what exists
        std::unique_ptr<Encoder> encoder{ new Encoder(std::move(impl)) };
        EncoderImpl& made = *encoder->impl;

        using StepFunction = EncodeError (*)(EncoderImpl&);
        const std::array<StepFunction, 6> k_Steps
        {
            CreateSession,
            BindSessionMemory,
            CreateParameters,
            WriteParameterSets,
            CreateResources,
            CreateCommands,
        };

        for (EncodeError (*step)(EncoderImpl&) : k_Steps)
        {
            const EncodeError stepError = step(made);

            if (stepError != EncodeError::Success)
            {
                return std::unexpected(stepError);
            }

        }

        return encoder;
    }

    Encoder::~Encoder()
    {
        DestroyAll(*impl);
    }

    SourceSlot Encoder::NextSource() const noexcept
    {
        const int64_t slotCount = static_cast<int64_t>(impl->Frames.size());
        const int32_t index = static_cast<int32_t>(impl->SubmittedFrames % slotCount);
        const FrameSlot& frame = impl->Frames[index];

        return SourceSlot
        {
            .Index = index,
            .Image = frame.SourceImage,
            .LastRead = rhi::GpuWait{ impl->Timeline->Handle(), frame.EncodeValue, frame.EncodeValue != 0u },
        };
    }

    EncodeError Encoder::Submit(const SourceSlot& slot, const rhi::GpuWait& ready)
    {
        const SourceSlot expected = NextSource();

        if (slot.Index != expected.Index || slot.Image != expected.Image)
        {
            return EncodeError::WrongSourceSlot;
        }

        FrameSlot& frame = impl->Frames[slot.Index];

        // every frame is in flight: the oldest one is this slot's, so wait for it and hand it on
        if (frame.PendingFrame >= 0)
        {
            const EncodeError waited = WaitForValue(*impl, frame.EncodeValue, k_RingWaitTimeoutNs);

            if (waited != EncodeError::Success)
            {
                return waited;
            }

            if (const EncodeError collected = Collect(); collected != EncodeError::Success)
            {
                return collected;
            }

        }

        const int64_t frameIndex = impl->SubmittedFrames;
        const detail::FramePlan plan = detail::PlanFrame(impl->Config, frameIndex);

        const uint64_t signalValue = impl->LastValue + 1u;

        const EncodeError recorded = RecordFrame(*impl, frame, plan, signalValue);

        if (recorded != EncodeError::Success)
        {
            return recorded;
        }

        const VkCommandBuffer commands = frame.Pool->GetCommandBuffer(0u).As<VkCommandBuffer>();

        const EncodeError submitted = SubmitCommands(*impl, commands, ready, signalValue);

        if (submitted != EncodeError::Success)
        {
            return submitted;
        }

        impl->LastValue = signalValue;
        impl->SessionReset = true;
        frame.EncodeValue = signalValue;
        frame.PendingFrame = frameIndex;
        frame.Kind = KindOf(plan);

        if (plan.SetupSlot >= 0)
        {
            DpbSlot& setup = impl->Dpb[plan.SetupSlot];
            setup.Initialized = true;
            setup.Reference = StdVideoEncodeH265ReferenceInfo{};
            setup.Reference.pic_type = plan.PictureType;
            setup.Reference.PicOrderCntVal = plan.PicOrderCount;
            setup.Reference.TemporalId = 0u;
        }

        ++impl->SubmittedFrames;
        ++impl->Statistics.FramesSubmitted;
        return EncodeError::Success;
    }

    EncodeError Encoder::Collect()
    {
        const uint64_t completed = CompletedValue(*impl);
        const int64_t slotCount = static_cast<int64_t>(impl->Frames.size());

        while (impl->CollectedFrames < impl->SubmittedFrames)
        {
            FrameSlot& frame = impl->Frames[impl->CollectedFrames % slotCount];

            if (frame.EncodeValue > completed)
            {
                break;
            }

            if (const EncodeError collected = CollectFrame(*impl, frame); collected != EncodeError::Success)
            {
                return collected;
            }

            ++impl->CollectedFrames;
        }

        return EncodeError::Success;
    }

    EncodeError Encoder::Finish(uint64_t timeout_ns)
    {
        const EncodeError waited = WaitForValue(*impl, impl->LastValue, timeout_ns);

        if (waited != EncodeError::Success)
        {
            return waited;
        }

        if (const EncodeError collected = Collect(); collected != EncodeError::Success)
        {
            return collected;
        }

        return impl->Sink->Flush();
    }

    EncodeError Encoder::WaitForGpu(uint64_t timeout_ns) const
    {
        return WaitForValue(*impl, impl->LastValue, timeout_ns);
    }

    rhi::GpuWait Encoder::LastSubmit() const noexcept
    {
        return rhi::GpuWait{ impl->Timeline->Handle(), impl->LastValue, impl->LastValue != 0u };
    }

    const EncoderInfo& Encoder::Info() const noexcept
    {
        return impl->Info;
    }

    EncoderStatistics Encoder::Statistics() const noexcept
    {
        return impl->Statistics;
    }

    Encoder::Encoder(std::unique_ptr<EncoderImpl>&& _impl) noexcept :
        impl{ std::move(_impl) }
    {}

    namespace
    {
        EncodeError CheckDevice(EncoderImpl& impl, rhi::RhiSystem& rhi_system, const EncoderConfig& config)
        {
            const rhi::Device* device = rhi_system.GetDevice();

            if (device->GetVideoEncodeQueueCount() == 0u)
            {
                return EncodeError::NoEncodeQueue;
            }

            if (config.QueueIndex < 0 ||
                std::cmp_greater_equal(config.QueueIndex, device->GetVideoEncodeQueueCount()))
            {
                return EncodeError::InvalidConfig;
            }

            impl.RhiDevice = device;
            impl.DeviceHandle = device->Handle();
            impl.Device = device->Handle().As<VkDevice>();
            impl.PhysicalDevice = device->GetPhysicalDevice().As<VkPhysicalDevice>();
            impl.Queue = device->GetVideoEncodeQueue(static_cast<uint32_t>(config.QueueIndex)).As<VkQueue>();
            impl.QueueFamily = device->GetQueueFamilyIndices().VideoEncode;

            const VkInstance instance = rhi_system.GetInstance()->Handle().As<VkInstance>();
            const bool loaded = detail::LoadVideoFunctions(instance, impl.Device, impl.Functions);
            return loaded ? EncodeError::Success : EncodeError::NoEncodeQueue;
        }

        void FillProfile(HevcProfile& profile) noexcept
        {
            profile.H265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
            profile.H265.stdProfileIdc = STD_VIDEO_H265_PROFILE_IDC_MAIN;

            profile.Profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
            profile.Profile.pNext = &profile.H265;
            profile.Profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
            profile.Profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
            profile.Profile.lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
            profile.Profile.chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;

            profile.List.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
            profile.List.profileCount = 1u;
            profile.List.pProfiles = &profile.Profile;
        }

        EncodeError QueryCapabilities(EncoderImpl& impl)
        {
            detail::HevcCapabilities& capabilities = impl.Capabilities;
            capabilities.H265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR;
            capabilities.Encode.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;
            capabilities.Encode.pNext = &capabilities.H265;
            capabilities.Video.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
            capabilities.Video.pNext = &capabilities.Encode;

            const VkResult result = impl.Functions.GetPhysicalDeviceVideoCapabilities(impl.PhysicalDevice,
                                                                                      &impl.Profile.Profile,
                                                                                      &capabilities.Video);

            // the chain points into this struct, which is copied later: clear the pointers so that no copy
            // keeps them
            capabilities.Video.pNext = nullptr;
            capabilities.Encode.pNext = nullptr;
            return result == VK_SUCCESS ? EncodeError::Success : EncodeError::ProfileUnsupported;
        }

        EncodeError CheckFormats(EncoderImpl& impl, const rhi::Device& device)
        {
            if (!HasNv12For(impl, VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR))
            {
                return EncodeError::FormatUnsupported;
            }

            if (impl.DpbCount > 0 && !HasNv12For(impl, VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR))
            {
                return EncodeError::FormatUnsupported;
            }

            // the conversion writes the planes through r8 and rg8 storage views
            VkFormatProperties lumaFormat{};
            VkFormatProperties chromaFormat{};
            vkGetPhysicalDeviceFormatProperties(impl.PhysicalDevice, VK_FORMAT_R8_UNORM, &lumaFormat);
            vkGetPhysicalDeviceFormatProperties(impl.PhysicalDevice, VK_FORMAT_R8G8_UNORM, &chromaFormat);

            constexpr VkFormatFeatureFlags k_Storage = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
            const bool lumaStorage = (lumaFormat.optimalTilingFeatures & k_Storage) != 0u;
            const bool chromaStorage = (chromaFormat.optimalTilingFeatures & k_Storage) != 0u;
            const bool extendedFormats =
                device.IsFeatureEnabled("VkPhysicalDeviceFeatures.shaderStorageImageExtendedFormats");
            const bool planeStorage = lumaStorage && chromaStorage && extendedFormats;
            return planeStorage ? EncodeError::Success : EncodeError::FormatUnsupported;
        }

        bool HasNv12For(EncoderImpl& impl, VkImageUsageFlags usage)
        {
            const VkPhysicalDeviceVideoFormatInfoKHR formatInfo
            {
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR,
                &impl.Profile.List,
                usage
            };

            const auto getFormats = impl.Functions.GetPhysicalDeviceVideoFormatProperties;
            uint32_t count = 0u;

            if (getFormats(impl.PhysicalDevice, &formatInfo, &count, nullptr) != VK_SUCCESS)
            {
                return false;
            }

            const VkVideoFormatPropertiesKHR emptyFormat{ VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR };
            std::vector<VkVideoFormatPropertiesKHR> formats(count, emptyFormat);

            if (getFormats(impl.PhysicalDevice, &formatInfo, &count, formats.data()) != VK_SUCCESS)
            {
                return false;
            }

            const auto isNv12 = [](const VkVideoFormatPropertiesKHR& format)
            {
                return format.format == k_Nv12Format;
            };

            return std::ranges::any_of(formats, isNv12);
        }

        void FillInfo(EncoderImpl& impl) noexcept
        {
            const detail::HevcChoices& choices = impl.Choices;
            const detail::HevcCapabilities& capabilities = impl.Capabilities;
            EncoderInfo& info = impl.Info;

            info.CodedWidth = choices.CodedWidth;
            info.CodedHeight = choices.CodedHeight;
            info.CtbSize = 1 << choices.Log2CtbSize;
            info.MinTransformSize = 1 << choices.Log2MinTransformSize;
            info.MaxTransformSize = 1 << choices.Log2MaxTransformSize;
            info.LevelTimesTen = detail::LevelTimesTen(choices.Level);
            info.QualityLevelCount = static_cast<int32_t>(capabilities.Encode.maxQualityLevels);
            info.MinQp = capabilities.H265.minQp;
            info.MaxQp = capabilities.H265.maxQp;
            info.QueueFamilyIndex = static_cast<int32_t>(impl.QueueFamily);

            // the raw NV12 size bounds an intra frame at any sane QP; the alignment comes from the profile
            const int64_t rawBytes = int64_t{ choices.CodedWidth } * choices.CodedHeight * 3 / 2;
            const VkDeviceSize deviceAlignment = capabilities.Video.minBitstreamBufferSizeAlignment;
            const int64_t alignment = std::max<int64_t>(static_cast<int64_t>(deviceAlignment), 1);
            const int64_t neededBytes = rawBytes + k_BitstreamHeadroomBytes;
            info.BitstreamBytesPerFrame = (neededBytes + alignment - 1) / alignment * alignment;
        }

        void FillRateControl(EncoderImpl& impl) noexcept
        {
            const EncoderConfig& config = impl.Config;
            RateControlState& state = impl.RateControl;

            state.Quality.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR;
            state.Quality.qualityLevel = static_cast<uint32_t>(config.QualityLevel);

            state.Info.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR;
            state.Info.rateControlMode = impl.Choices.RateControlMode;

            if (config.Rate == RateControl::ConstantQp)
            {
                return;
            }

            state.Layer.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR;
            state.Layer.averageBitrate = static_cast<uint64_t>(config.AverageBitrateKbps) * 1000u;
            state.Layer.maxBitrate = static_cast<uint64_t>(config.MaximumBitrateKbps) * 1000u;
            state.Layer.frameRateNumerator = static_cast<uint32_t>(config.FrameRateNumerator);
            state.Layer.frameRateDenominator = static_cast<uint32_t>(config.FrameRateDenominator);

            state.H265.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR;
            state.H265.flags = VK_VIDEO_ENCODE_H265_RATE_CONTROL_REGULAR_GOP_BIT_KHR |
                               VK_VIDEO_ENCODE_H265_RATE_CONTROL_REFERENCE_PATTERN_FLAT_BIT_KHR;
            state.H265.gopFrameCount = static_cast<uint32_t>(config.GopLength);
            state.H265.idrPeriod = static_cast<uint32_t>(config.GopLength);
            state.H265.consecutiveBFrameCount = 0u;
            state.H265.subLayerCount = 1u;

            state.Info.pNext = &state.H265;
            state.Info.layerCount = 1u;
            state.Info.pLayers = &state.Layer;
            state.Info.virtualBufferSizeInMs = k_VirtualBufferMs;
            state.Info.initialVirtualBufferSizeInMs = k_InitialVirtualBufferMs;
        }

        EncodeError CreateSession(EncoderImpl& impl)
        {
            const VkExtent2D codedExtent
            {
                static_cast<uint32_t>(impl.Choices.CodedWidth),
                static_cast<uint32_t>(impl.Choices.CodedHeight)
            };

            const VkVideoSessionCreateInfoKHR sessionInfo
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR,
                .pNext = nullptr,
                .queueFamilyIndex = impl.QueueFamily,
                .flags = 0u,
                .pVideoProfile = &impl.Profile.Profile,
                .pictureFormat = k_Nv12Format,
                .maxCodedExtent = codedExtent,
                .referencePictureFormat = k_Nv12Format,
                .maxDpbSlots = static_cast<uint32_t>(impl.Choices.DpbSlots),
                .maxActiveReferencePictures = static_cast<uint32_t>(impl.Choices.ActiveReferences),
                .pStdHeaderVersion = &impl.Capabilities.Video.stdHeaderVersion,
            };

            const VkResult created = impl.Functions.CreateVideoSession(impl.Device,
                                                                       &sessionInfo,
                                                                       nullptr,
                                                                       &impl.Session);

            if (created != VK_SUCCESS)
            {
                impl.Session = VK_NULL_HANDLE;
                return EncodeError::SessionCreationFailed;
            }

            return EncodeError::Success;
        }

        EncodeError BindSessionMemory(EncoderImpl& impl)
        {
            const auto getRequirements = impl.Functions.GetVideoSessionMemoryRequirements;
            uint32_t count = 0u;

            if (getRequirements(impl.Device, impl.Session, &count, nullptr) != VK_SUCCESS)
            {
                return EncodeError::SessionMemoryFailed;
            }

            const VkVideoSessionMemoryRequirementsKHR emptyRequirement
            {
                VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR,
            };
            std::vector<VkVideoSessionMemoryRequirementsKHR> requirements(count, emptyRequirement);

            if (getRequirements(impl.Device, impl.Session, &count, requirements.data()) != VK_SUCCESS)
            {
                return EncodeError::SessionMemoryFailed;
            }

            std::vector<VkBindVideoSessionMemoryInfoKHR> bindings;
            bindings.reserve(count);
            impl.SessionMemory.reserve(count);

            for (const VkVideoSessionMemoryRequirementsKHR& requirement : requirements)
            {
                const VkMemoryRequirements& memoryRequirements = requirement.memoryRequirements;
                const uint32_t typeBits = memoryRequirements.memoryTypeBits;
                const int32_t memoryType = FindMemoryType(impl.PhysicalDevice, typeBits);

                if (memoryType < 0)
                {
                    return EncodeError::SessionMemoryFailed;
                }

                const VkMemoryAllocateInfo allocateInfo
                {
                    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                    nullptr,
                    memoryRequirements.size,
                    static_cast<uint32_t>(memoryType)
                };
                VkDeviceMemory memory = VK_NULL_HANDLE;

                if (vkAllocateMemory(impl.Device, &allocateInfo, nullptr, &memory) != VK_SUCCESS)
                {
                    return EncodeError::SessionMemoryFailed;
                }

                impl.SessionMemory.push_back(memory);
                bindings.push_back(VkBindVideoSessionMemoryInfoKHR
                {
                    VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR,
                    nullptr,
                    requirement.memoryBindIndex,
                    memory,
                    0u,
                    memoryRequirements.size
                });
            }

            const uint32_t bindingCount = static_cast<uint32_t>(bindings.size());
            const VkResult bound = impl.Functions.BindVideoSessionMemory(impl.Device,
                                                                         impl.Session,
                                                                         bindingCount,
                                                                         bindings.data());
            return bound == VK_SUCCESS ? EncodeError::Success : EncodeError::SessionMemoryFailed;
        }

        // device-local first; any type the requirement allows after that
        int32_t FindMemoryType(VkPhysicalDevice physical_device, uint32_t type_bits) noexcept
        {
            VkPhysicalDeviceMemoryProperties properties{};
            vkGetPhysicalDeviceMemoryProperties(physical_device, &properties);
            int32_t anyType = -1;

            for (uint32_t typeIndex = 0u; typeIndex < properties.memoryTypeCount; ++typeIndex)
            {
                if ((type_bits & (1u << typeIndex)) == 0u)
                {
                    continue;
                }

                const VkMemoryPropertyFlags flags = properties.memoryTypes[typeIndex].propertyFlags;

                if ((flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0u)
                {
                    return static_cast<int32_t>(typeIndex);
                }

                if (anyType < 0)
                {
                    anyType = static_cast<int32_t>(typeIndex);
                }

            }

            return anyType;
        }

        EncodeError CreateParameters(EncoderImpl& impl)
        {
            const detail::HevcParameterSets sets{ impl.Config, impl.Choices };

            const VkVideoEncodeH265SessionParametersAddInfoKHR addInfo
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR,
                .pNext = nullptr,
                .stdVPSCount = 1u,
                .pStdVPSs = &sets.Vps,
                .stdSPSCount = 1u,
                .pStdSPSs = &sets.Sps,
                .stdPPSCount = 1u,
                .pStdPPSs = &sets.Pps,
            };

            // the parameters must be made with the quality level that the session will use
            const VkVideoEncodeQualityLevelInfoKHR quality
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR,
                nullptr,
                impl.RateControl.Quality.qualityLevel
            };

            const VkVideoEncodeH265SessionParametersCreateInfoKHR h265Info
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR,
                .pNext = &quality,
                .maxStdVPSCount = 1u,
                .maxStdSPSCount = 1u,
                .maxStdPPSCount = 1u,
                .pParametersAddInfo = &addInfo,
            };

            const VkVideoSessionParametersCreateInfoKHR createInfo
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
                .pNext = &h265Info,
                .flags = 0u,
                .videoSessionParametersTemplate = VK_NULL_HANDLE,
                .videoSession = impl.Session,
            };

            const VkResult created = impl.Functions.CreateVideoSessionParameters(impl.Device,
                                                                                 &createInfo,
                                                                                 nullptr,
                                                                                 &impl.Parameters);

            if (created != VK_SUCCESS)
            {
                impl.Parameters = VK_NULL_HANDLE;
                return EncodeError::ParametersCreationFailed;
            }

            return EncodeError::Success;
        }

        EncodeError WriteParameterSets(EncoderImpl& impl)
        {
            const VkVideoEncodeH265SessionParametersGetInfoKHR h265Get
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR,
                .pNext = nullptr,
                .writeStdVPS = VK_TRUE,
                .writeStdSPS = VK_TRUE,
                .writeStdPPS = VK_TRUE,
                .stdVPSId = 0u,
                .stdSPSId = 0u,
                .stdPPSId = 0u,
            };
            const VkVideoEncodeSessionParametersGetInfoKHR getInfo
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR,
                &h265Get,
                impl.Parameters
            };

            VkVideoEncodeH265SessionParametersFeedbackInfoKHR h265Feedback
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_FEEDBACK_INFO_KHR,
            };

            VkVideoEncodeSessionParametersFeedbackInfoKHR feedback
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR,
                &h265Feedback
            };

            const auto getEncoded = impl.Functions.GetEncodedVideoSessionParameters;
            size_t size = 0u;

            if (getEncoded(impl.Device, &getInfo, &feedback, &size, nullptr) != VK_SUCCESS || size == 0u)
            {
                return EncodeError::HeaderReadbackFailed;
            }

            std::vector<std::byte> bytes(size);

            if (getEncoded(impl.Device, &getInfo, &feedback, &size, bytes.data()) != VK_SUCCESS)
            {
                return EncodeError::HeaderReadbackFailed;
            }

            bytes.resize(size);
            impl.Info.ParameterSetsOverridden = feedback.hasOverrides == VK_TRUE;
            impl.Statistics.ParameterSetBytes = static_cast<int64_t>(size);
            return impl.Sink->WriteParameterSets(bytes);
        }

        EncodeError CreateResources(EncoderImpl& impl)
        {
            impl.Frames.resize(static_cast<size_t>(impl.Config.FramesInFlight));

            // the Loom conversion pass writes the planes through storage views, and the encoder reads the
            // whole image
            const ImageUsageBits sourceUsage = ImageUsageBits::VideoEncodeSource |
                                               ImageUsageBits::ComputeShaderUAV;

            for (auto&& [index, frame] : std::views::enumerate(impl.Frames))
            {
                const std::string sourceName = std::format("VideoEncode.Source#{}", index);
                EncodeResult<GraphicsResource> image = CreateNv12Image(impl, sourceUsage, sourceName);

                if (!image.has_value())
                {
                    return image.error();
                }

                frame.SourceImage = *image;
                EncodeResult<GraphicsResource> view = CreateNv12View(impl,
                                                                     frame.SourceImage,
                                                                     ImageUsageBits::VideoEncodeSource);

                if (!view.has_value())
                {
                    return view.error();
                }

                frame.SourceView = *view;

                const EncodeError bitstreamError = CreateBitstream(impl, frame, static_cast<int32_t>(index));

                if (bitstreamError != EncodeError::Success)
                {
                    return bitstreamError;
                }

            }

            for (int32_t slotIndex = 0; slotIndex < impl.DpbCount; ++slotIndex)
            {
                DpbSlot& slot = impl.Dpb[slotIndex];
                const std::string dpbName = std::format("VideoEncode.Dpb#{}", slotIndex);
                EncodeResult<GraphicsResource> image = CreateNv12Image(impl,
                                                                       ImageUsageBits::VideoEncodeDpb,
                                                                       dpbName);

                if (!image.has_value())
                {
                    return image.error();
                }

                slot.Image = *image;
                EncodeResult<GraphicsResource> view = CreateNv12View(impl,
                                                                     slot.Image,
                                                                     ImageUsageBits::VideoEncodeDpb);

                if (!view.has_value())
                {
                    return view.error();
                }

                slot.View = *view;
            }

            return EncodeError::Success;
        }

        EncodeResult<GraphicsResource> WaitForResource(ResourceContext& resources,
                                                       ResourceFuture& future,
                                                       std::string_view what)
        {
            if (resources.Wait(future, k_ResourceTimeoutNs) != rhi::FutureState::Complete)
            {
                std::println(stderr,
                             "video::Encoder: ResourceContext failed to make {}: {}",
                             what,
                             rhi::ToString(future.Error()));
                return std::unexpected(EncodeError::ResourceCreationFailed);
            }

            return future.Get();
        }

        EncodeResult<GraphicsResource> CreateNv12Image(EncoderImpl& impl,
                                                       ImageUsageBits usage,
                                                       std::string_view name)
        {
            ImageCreateInfo info{};
            info.Domain = ResourceDomain::GPUOnly;
            info.Usage = usage;
            info.Type = ImageType::Type2D;
            info.Format = ImageFormat{ ImageComponentFormats::G8_B8R8_2Plane420, ImageDataType::UNorm };
            info.Width = static_cast<uint32_t>(impl.Choices.CodedWidth);
            info.Height = static_cast<uint32_t>(impl.Choices.CodedHeight);
            info.Depth = 1u;
            info.Name = name;

            ResourceFuture future =
                rhi::video::CreateVideoImage(*impl.Resources, info, impl.Profile.List);
            return WaitForResource(*impl.Resources, future, name);
        }

        // a whole-image view in the NV12 format, with only the video usage: the planes' storage usage
        // is not a usage of the multi-planar format
        EncodeResult<GraphicsResource> CreateNv12View(EncoderImpl& impl,
                                                      GraphicsResource image,
                                                      ImageUsageBits usage)
        {
            ImageViewCreateInfo viewInfo{};
            viewInfo.ViewType = ImageViewType::Type2D;
            viewInfo.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
            viewInfo.Usage = usage;

            ResourceFuture future = impl.Resources->CreateImageView(image, viewInfo);
            return WaitForResource(*impl.Resources, future, "an NV12 picture view");
        }

        EncodeError CreateBitstream(EncoderImpl& impl, FrameSlot& frame, int32_t index)
        {
            const std::string name = std::format("VideoEncode.Bitstream#{}", index);
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::GPUToCPU;
            info.Usage = BufferUsageBits::VideoEncodeDestination;
            info.Size = static_cast<size_t>(impl.Info.BitstreamBytesPerFrame);
            info.Name = name;

            ResourceFuture future =
                rhi::video::CreateVideoBuffer(*impl.Resources, info, impl.Profile.List);
            EncodeResult<GraphicsResource> buffer = WaitForResource(*impl.Resources, future, name);

            if (!buffer.has_value())
            {
                return buffer.error();
            }

            frame.Bitstream = *buffer;

            // mapped once, for the life of the encoder
            rhi::ResourceFuture<void*> mapped = impl.Resources->MapBuffer(frame.Bitstream, info.Size, 0u);

            const rhi::FutureState mapState = impl.Resources->Wait(mapped, k_ResourceTimeoutNs);
            const bool mapComplete = mapState == rhi::FutureState::Complete;

            if (!mapComplete || mapped.Get() == nullptr)
            {
                std::println(stderr,
                             "video::Encoder: ResourceContext failed to map {}: {}",
                             name,
                             rhi::ToString(mapped.Error()));
                return EncodeError::ResourceCreationFailed;
            }

            const std::byte* const mappedBytes = static_cast<const std::byte*>(mapped.Get());
            frame.BitstreamData = std::span<const std::byte>(mappedBytes, info.Size);
            return EncodeError::Success;
        }

        EncodeError CreateCommands(EncoderImpl& impl)
        {
            // the pool type matters only to DX12; on Vulkan the queue family decides
            for (FrameSlot& frame : impl.Frames)
            {
                rhi::CommandPool& pool =
                    frame.Pool.emplace(impl.DeviceHandle, rhi::CommandPool::Type::Compute, impl.QueueFamily);

                if (pool.Handle().Get() == 0u || pool.AllocateCommandBuffers(1u).IsFailure())
                {
                    return EncodeError::CommandSetupFailed;
                }

            }

            // the profile must be in the chain of a video encode feedback pool
            const VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedbackInfo
            {
                VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR,
                &impl.Profile.Profile,
                VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
                    VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR,
            };

            const VkQueryPoolCreateInfo queryInfo
            {
                VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                &feedbackInfo,
                0u,
                VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR,
                static_cast<uint32_t>(impl.Frames.size()),
                0u
            };

            if (vkCreateQueryPool(impl.Device, &queryInfo, nullptr, &impl.FeedbackQueries) != VK_SUCCESS)
            {
                impl.FeedbackQueries = VK_NULL_HANDLE;
                return EncodeError::CommandSetupFailed;
            }

            // a block is held from its frame's recording to its frame's collect: one per slot, and one
            // spare, as GpuTimers asks for a loop that collects before it records
            const rhi::GpuTimersCreateInfo timersInfo
            {
                .QueueFamily = impl.QueueFamily,
                .BlockCount = static_cast<uint32_t>(impl.Frames.size()) + 1u,
                .MaxScopesPerBlock = 1u,
            };
            const rhi::GpuTimers& timers = impl.Timers.emplace(*impl.RhiDevice, timersInfo);
            impl.Info.HasGpuTimes = timers.Active();

            impl.Timeline = std::make_unique<rhi::TimelineSemaphore>(impl.DeviceHandle);
            const bool timelineMade = impl.Timeline->Handle().Get() != 0u;
            return timelineMade ? EncodeError::Success : EncodeError::CommandSetupFailed;
        }

        void DestroyAll(EncoderImpl& impl) noexcept
        {
            // the GPU must be done with every frame before anything goes
            if (impl.Timeline != nullptr && impl.LastValue != 0u)
            {
                [[maybe_unused]] const EncodeError waited =
                    WaitForValue(impl, impl.LastValue, k_ShutdownTimeoutNs);
            }

            for (FrameSlot& frame : impl.Frames)
            {
                frame.Pool.reset();
            }

            impl.Timers.reset();

            if (impl.FeedbackQueries != VK_NULL_HANDLE)
            {
                vkDestroyQueryPool(impl.Device, impl.FeedbackQueries, nullptr);
            }

            if (impl.Parameters != VK_NULL_HANDLE)
            {
                impl.Functions.DestroyVideoSessionParameters(impl.Device, impl.Parameters, nullptr);
            }

            if (impl.Session != VK_NULL_HANDLE)
            {
                impl.Functions.DestroyVideoSession(impl.Device, impl.Session, nullptr);
            }

            for (VkDeviceMemory memory : impl.SessionMemory)
            {
                vkFreeMemory(impl.Device, memory, nullptr);
            }

            for (FrameSlot& frame : impl.Frames)
            {
                if (!frame.BitstreamData.empty())
                {
                    const size_t mappedSize = frame.BitstreamData.size();
                    rhi::OperationFuture unmapped =
                        impl.Resources->UnmapBuffer(frame.Bitstream, mappedSize, 0u);
                    [[maybe_unused]] const rhi::FutureState state =
                        impl.Resources->Wait(unmapped, k_ResourceTimeoutNs);
                }

                // the image retires its view with it
                DestroyResource(*impl.Resources, frame.Bitstream);
                DestroyResource(*impl.Resources, frame.SourceImage);
            }

            for (DpbSlot& slot : impl.Dpb)
            {
                DestroyResource(*impl.Resources, slot.Image);
            }

            impl.Timeline.reset();
        }

        void DestroyResource(ResourceContext& resources, GraphicsResource resource) noexcept
        {
            if (!resource)
            {
                return;
            }

            rhi::OperationFuture destroyed = resources.DestroyResource(resource);
            // ideally wouldn't wait for this, because even in shutdown state the context should flush it's
            // own destroy messages before exiting... maybe reassess if we need this soonish
            [[maybe_unused]] const rhi::FutureState state = resources.Wait(destroyed, k_ResourceTimeoutNs);
        }

        EncodeError WaitForValue(const EncoderImpl& impl, uint64_t value, uint64_t timeout_ns) noexcept
        {
            if (value == 0u)
            {
                return EncodeError::Success;
            }

            const VkSemaphore semaphore = impl.Timeline->Handle().As<VkSemaphore>();
            const VkSemaphoreWaitInfo waitInfo
            {
                VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                nullptr,
                0u,
                1u,
                &semaphore,
                &value
            };

            const VkResult waited = vkWaitSemaphores(impl.Device, &waitInfo, timeout_ns);
            return waited == VK_SUCCESS ? EncodeError::Success : EncodeError::WaitFailed;
        }

        uint64_t CompletedValue(const EncoderImpl& impl) noexcept
        {
            uint64_t value = 0u;
            const VkSemaphore semaphore = impl.Timeline->Handle().As<VkSemaphore>();
            const VkResult result = vkGetSemaphoreCounterValue(impl.Device, semaphore, &value);
            return result == VK_SUCCESS ? value : 0u;
        }

        EncodeError CollectFrame(EncoderImpl& impl, FrameSlot& frame)
        {
            // the order of the values follows the order of the feedback flag bits, then the status
            struct FeedbackResult
            {
                uint32_t Offset;
                uint32_t BytesWritten;
                int32_t Status;
            };

            const int64_t slotCount = static_cast<int64_t>(impl.Frames.size());
            const uint32_t query = static_cast<uint32_t>(frame.PendingFrame % slotCount);
            FeedbackResult result{};
            const VkResult read = vkGetQueryPoolResults(impl.Device,
                                                        impl.FeedbackQueries,
                                                        query,
                                                        1u,
                                                        sizeof(result),
                                                        &result,
                                                        sizeof(result),
                                                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR);

            if (read != VK_SUCCESS)
            {
                // the first bytes tell an empty buffer (the driver skipped the encode) from a written one
                const auto toByte = [](std::byte value)
                {
                    return std::to_integer<uint8_t>(value);
                };

                std::println(stderr,
                             "video::Encoder: frame {} feedback query read returned VkResult {}; "
                             "bitstream starts {::02x}",
                             frame.PendingFrame,
                             static_cast<int32_t>(read),
                             frame.BitstreamData.first<8>() | std::views::transform(toByte));
                return EncodeError::EncodeFailed;
            }

            if (result.Status == VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR)
            {
                return EncodeError::BitstreamOverflow;
            }

            if (result.Status != VK_QUERY_RESULT_STATUS_COMPLETE_KHR)
            {
                std::println(stderr,
                             "video::Encoder: frame {} feedback: status {}, offset {}, bytes {}",
                             frame.PendingFrame,
                             result.Status,
                             result.Offset,
                             result.BytesWritten);
                return EncodeError::EncodeFailed;
            }

            const EncodedFrame encoded
            {
                .Bytes = frame.BitstreamData.subspan(result.Offset, result.BytesWritten),
                .FrameIndex = frame.PendingFrame,
                .Kind = frame.Kind,
            };

            if (const EncodeError written = impl.Sink->WriteFrame(encoded); written != EncodeError::Success)
            {
                return written;
            }

            // the frame's timeline value has passed, so its block is complete
            impl.Timers->Collect(frame.EncodeValue + 1u);
            const double gpuNanoseconds = impl.Timers->TakeBusyNanoseconds();
            impl.Statistics.EncodeGpuNanoseconds += static_cast<int64_t>(gpuNanoseconds);

            frame.PendingFrame = -1;
            ++impl.Statistics.FramesCollected;
            impl.Statistics.BitstreamBytes += result.BytesWritten;
            return EncodeError::Success;
        }

        EncodeError RecordFrame(EncoderImpl& impl,
                                FrameSlot& frame,
                                const detail::FramePlan& plan,
                                uint64_t signal_value)
        {
            // the slot's last encode has finished: Submit waited for it, or Collect saw it pass
            if (frame.Pool->Reset().IsFailure())
            {
                return EncodeError::SubmitFailed;
            }

            rhi::CommandBuffer commandBuffer{ frame.Pool->GetCommandBuffer(0u) };

            if (commandBuffer.Begin().IsFailure())
            {
                return EncodeError::SubmitFailed;
            }

            const VkCommandBuffer commands = commandBuffer.Handle().As<VkCommandBuffer>();
            const int32_t frameSlot = static_cast<int32_t>(&frame - impl.Frames.data());
            vkCmdResetQueryPool(commands, impl.FeedbackQueries, static_cast<uint32_t>(frameSlot), 1u);

            // the block's submission value is the frame's timeline value, which Collect compares
            {
                rhi::GpuTimerBlock block(*impl.Timers, commandBuffer, signal_value);
                rhi::ScopedGpuTimer encodeTimer(block, "VideoEncode");
                RecordEntryBarriers(impl, commands, frame, plan);
                RecordEncode(impl, commands, frame, plan, frameSlot);
            }

            // the host reads the bitstream after the timeline wait
            const VkMemoryBarrier2 toHost
            {
                VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                nullptr,
                VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
                VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR,
                VK_PIPELINE_STAGE_2_HOST_BIT,
                VK_ACCESS_2_HOST_READ_BIT,
            };
            VkDependencyInfo exitDependency = k_Dependency;
            exitDependency.memoryBarrierCount = 1u;
            exitDependency.pMemoryBarriers = &toHost;
            vkCmdPipelineBarrier2(commands, &exitDependency);

            const rhi::Result ended = commandBuffer.End();

            if (ended.IsFailure())
            {
                std::println(stderr,
                             "video::Encoder: ending the command buffer returned VkResult {} ({})",
                             ended.GetNativeResult(),
                             ended.GetMessage());
                return EncodeError::SubmitFailed;
            }

            return EncodeError::Success;
        }

        void RecordEntryBarriers(EncoderImpl& impl,
                                 VkCommandBuffer commands,
                                 const FrameSlot& frame,
                                 const detail::FramePlan& plan)
        {
            // the encodes before this one wrote the DPB (and read it): order them before this encode's
            // accesses
            const VkMemoryBarrier2 afterEarlierEncodes
            {
                VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                nullptr,
                VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
                VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR,
                VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
                VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR,
            };

            std::array<VkImageMemoryBarrier2, 1 + k_MaxReferenceSlots> imageBarriers{};
            uint32_t imageBarrierCount = 0u;

            // the writer left the source in General, and its submit's signal made the writes available. the
            // semaphore wait is at the encode stage, so this barrier's first scope starts there
            VkImageMemoryBarrier2& sourceBarrier = imageBarriers[imageBarrierCount++];
            sourceBarrier = k_ImageBarrier;
            sourceBarrier.srcStageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
            sourceBarrier.dstStageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
            sourceBarrier.dstAccessMask = VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR;
            sourceBarrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            sourceBarrier.newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR;
            sourceBarrier.image = reinterpret_cast<VkImage>(frame.SourceImage.VkHandle);

            // a DPB image is in the DPB layout from its first use on, and holds nothing before it
            for (int32_t slotIndex = 0; slotIndex < impl.DpbCount; ++slotIndex)
            {
                DpbSlot& slot = impl.Dpb[slotIndex];

                if (slot.Initialized || slotIndex != plan.SetupSlot)
                {
                    continue;
                }

                VkImageMemoryBarrier2& dpbBarrier = imageBarriers[imageBarrierCount++];
                dpbBarrier = k_ImageBarrier;
                dpbBarrier.dstStageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
                dpbBarrier.dstAccessMask = VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR |
                                           VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR;
                dpbBarrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                dpbBarrier.newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR;
                dpbBarrier.image = reinterpret_cast<VkImage>(slot.Image.VkHandle);
            }

            VkDependencyInfo dependency = k_Dependency;
            dependency.memoryBarrierCount = 1u;
            dependency.pMemoryBarriers = &afterEarlierEncodes;
            dependency.imageMemoryBarrierCount = imageBarrierCount;
            dependency.pImageMemoryBarriers = imageBarriers.data();
            vkCmdPipelineBarrier2(commands, &dependency);
        }

        void RecordEncode(EncoderImpl& impl,
                          VkCommandBuffer commands,
                          const FrameSlot& frame,
                          const detail::FramePlan& plan,
                          int32_t frame_slot)
        {
            const bool isIdr = plan.PictureType == STD_VIDEO_H265_PICTURE_TYPE_IDR;
            const bool hasSetup = plan.SetupSlot >= 0;
            const bool hasReference = plan.ReferenceSlot >= 0;

            // the picture resources: the source, the reconstructed picture, the reference
            const VkVideoPictureResourceInfoKHR sourcePicture = PictureOf(impl, frame.SourceView);
            VkVideoPictureResourceInfoKHR setupPicture{};
            VkVideoPictureResourceInfoKHR referencePicture{};

            if (hasSetup)
            {
                setupPicture = PictureOf(impl, impl.Dpb[plan.SetupSlot].View);
            }

            if (hasReference)
            {
                referencePicture = PictureOf(impl, impl.Dpb[plan.ReferenceSlot].View);
            }

            StdVideoEncodeH265ReferenceInfo setupReference{};
            setupReference.pic_type = plan.PictureType;
            setupReference.PicOrderCntVal = plan.PicOrderCount;

            VkVideoEncodeH265DpbSlotInfoKHR setupDpbInfo = k_DpbSlotInfo;
            setupDpbInfo.pStdReferenceInfo = &setupReference;

            VkVideoEncodeH265DpbSlotInfoKHR referenceDpbInfo = k_DpbSlotInfo;

            if (hasReference)
            {
                referenceDpbInfo.pStdReferenceInfo = &impl.Dpb[plan.ReferenceSlot].Reference;
            }

            VkVideoReferenceSlotInfoKHR setupSlot = k_ReferenceSlot;
            setupSlot.pNext = &setupDpbInfo;
            setupSlot.slotIndex = plan.SetupSlot;
            setupSlot.pPictureResource = &setupPicture;

            VkVideoReferenceSlotInfoKHR referenceSlot = k_ReferenceSlot;
            referenceSlot.pNext = &referenceDpbInfo;
            referenceSlot.slotIndex = plan.ReferenceSlot;
            referenceSlot.pPictureResource = &referencePicture;

            // the coding scope binds the reference in its slot, and the setup picture with no slot yet: the
            // encode activates the slot
            std::array<VkVideoReferenceSlotInfoKHR, k_MaxReferenceSlots> boundSlots{};
            uint32_t boundCount = 0u;

            if (hasReference)
            {
                boundSlots[boundCount++] = referenceSlot;
            }

            if (hasSetup)
            {
                VkVideoReferenceSlotInfoKHR& unboundSetup = boundSlots[boundCount++];
                unboundSetup = k_ReferenceSlot;
                unboundSetup.slotIndex = -1;
                unboundSetup.pPictureResource = &setupPicture;
            }

            // after the reset, every coding scope names the rate control state that the reset set
            const void* rateChain = nullptr;

            if (impl.SessionReset)
            {
                rateChain = &impl.RateControl.Info;
            }


            // with rate control on, the driver can plan the GOP's bits from the frames left in it
            const bool rateControlOn = impl.Config.Rate != RateControl::ConstantQp;
            const bool wantsGopRemaining = impl.Capabilities.H265.requiresGopRemainingFrames == VK_TRUE ||
                                           impl.Capabilities.H265.prefersGopRemainingFrames == VK_TRUE;
            const uint32_t remainingIntra = isIdr ? 1u : 0u;
            const VkVideoEncodeH265GopRemainingFrameInfoKHR gopRemaining
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_GOP_REMAINING_FRAME_INFO_KHR,
                rateChain,
                VK_TRUE,
                remainingIntra,
                static_cast<uint32_t>(plan.FramesLeftInGop) - remainingIntra,
                0u,
            };

            const void* beginChain = rateChain;

            if (rateControlOn && wantsGopRemaining)
            {
                beginChain = &gopRemaining;
            }


            const VkVideoEndCodingInfoKHR endInfo{ VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR, nullptr, 0u };

            // the first scope of the session only resets it: the reset leaves the rate control at its
            // default, which the scope that sets the real state must start from
            if (!impl.SessionReset)
            {
                const VkVideoBeginCodingInfoKHR resetBegin
                {
                    VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
                    nullptr,
                    0u,
                    impl.Session,
                    impl.Parameters,
                    0u,
                    nullptr
                };

                const VkVideoCodingControlInfoKHR reset
                {
                    VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
                    nullptr,
                    VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR
                };

                impl.Functions.CmdBeginVideoCoding(commands, &resetBegin);
                impl.Functions.CmdControlVideoCoding(commands, &reset);
                impl.Functions.CmdEndVideoCoding(commands, &endInfo);
            }

            const VkVideoBeginCodingInfoKHR beginInfo
            {
                VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
                beginChain,
                0u,
                impl.Session,
                impl.Parameters,
                boundCount,
                boundSlots.data(),
            };
            impl.Functions.CmdBeginVideoCoding(commands, &beginInfo);

            if (!impl.SessionReset)
            {
                impl.RateControl.Quality.pNext = &impl.RateControl.Info;
                const VkVideoCodingControlInfoKHR control
                {
                    VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
                    &impl.RateControl.Quality,
                    VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR |
                        VK_VIDEO_CODING_CONTROL_ENCODE_QUALITY_LEVEL_BIT_KHR,
                };
                impl.Functions.CmdControlVideoCoding(commands, &control);
            }

            StdVideoEncodeH265SliceSegmentHeader sliceHeader{};
            sliceHeader.flags.first_slice_segment_in_pic_flag = 1u;
            sliceHeader.flags.slice_sao_luma_flag = impl.Choices.SampleAdaptiveOffset ? 1u : 0u;
            sliceHeader.flags.slice_sao_chroma_flag = impl.Choices.SampleAdaptiveOffset ? 1u : 0u;
            sliceHeader.flags.slice_loop_filter_across_slices_enabled_flag = 1u;
            sliceHeader.slice_type = isIdr ? STD_VIDEO_H265_SLICE_TYPE_I : STD_VIDEO_H265_SLICE_TYPE_P;
            sliceHeader.MaxNumMergeCand = 5u;

            // with rate control off every slice has the config's QP, and with it on the driver chooses
            const int32_t constantQp = rateControlOn ? 0 : impl.Config.ConstantQp;
            const VkVideoEncodeH265NaluSliceSegmentInfoKHR slice
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
                nullptr,
                constantQp,
                &sliceHeader
            };

            // a P frame's one reference is the frame before it: POC - 1, the first negative picture of the
            // set
            StdVideoH265ShortTermRefPicSet shortTermSet{};
            shortTermSet.num_negative_pics = 1u;
            shortTermSet.delta_poc_s0_minus1[0] = 0u;
            shortTermSet.used_by_curr_pic_s0_flag = 1u;

            StdVideoEncodeH265ReferenceListsInfo referenceLists{};
            constexpr uint8_t k_NoReference = static_cast<uint8_t>(STD_VIDEO_H265_NO_REFERENCE_PICTURE);
            std::ranges::fill(referenceLists.RefPicList0, k_NoReference);
            std::ranges::fill(referenceLists.RefPicList1, k_NoReference);
            referenceLists.RefPicList0[0] = static_cast<uint8_t>(plan.ReferenceSlot);

            StdVideoEncodeH265PictureInfo pictureInfo{};
            pictureInfo.flags.is_reference = impl.Config.Gop == GopStructure::IntraPredicted ? 1u : 0u;
            pictureInfo.flags.IrapPicFlag = isIdr ? 1u : 0u;
            pictureInfo.flags.pic_output_flag = 1u;
            pictureInfo.pic_type = plan.PictureType;
            pictureInfo.PicOrderCntVal = plan.PicOrderCount;
            pictureInfo.pRefLists = hasReference ? &referenceLists : nullptr;
            pictureInfo.pShortTermRefPicSet = hasReference ? &shortTermSet : nullptr;

            const VkVideoEncodeH265PictureInfoKHR h265Picture
            {
                VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR,
                nullptr,
                1u,
                &slice,
                &pictureInfo
            };

            const VkVideoEncodeInfoKHR encodeInfo
            {
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
                .pNext = &h265Picture,
                .flags = 0u,
                .dstBuffer = reinterpret_cast<VkBuffer>(frame.Bitstream.VkHandle),
                .dstBufferOffset = 0u,
                .dstBufferRange = static_cast<VkDeviceSize>(impl.Info.BitstreamBytesPerFrame),
                .srcPictureResource = sourcePicture,
                .pSetupReferenceSlot = hasSetup ? &setupSlot : nullptr,
                .referenceSlotCount = hasReference ? 1u : 0u,
                .pReferenceSlots = hasReference ? &referenceSlot : nullptr,
                .precedingExternallyEncodedBytes = 0u,
            };

            vkCmdBeginQuery(commands, impl.FeedbackQueries, static_cast<uint32_t>(frame_slot), 0u);
            impl.Functions.CmdEncodeVideo(commands, &encodeInfo);
            vkCmdEndQuery(commands, impl.FeedbackQueries, static_cast<uint32_t>(frame_slot));
            impl.Functions.CmdEndVideoCoding(commands, &endInfo);
        }

        VkVideoPictureResourceInfoKHR PictureOf(const EncoderImpl& impl, GraphicsResource view) noexcept
        {
            const VkExtent2D codedExtent
            {
                static_cast<uint32_t>(impl.Choices.CodedWidth),
                static_cast<uint32_t>(impl.Choices.CodedHeight)
            };

            return VkVideoPictureResourceInfoKHR
            {
                VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
                nullptr,
                VkOffset2D{ 0, 0 },
                codedExtent,
                0u,
                reinterpret_cast<VkImageView>(view.VkViewHandle),
            };
        }

        EncodeError SubmitCommands(EncoderImpl& impl,
                                   VkCommandBuffer commands,
                                   const rhi::GpuWait& ready,
                                   uint64_t signal_value)
        {
            const bool waits = ready.Submitted && ready.Value != 0u;

            VkSemaphoreSubmitInfo waitInfo = k_SemaphoreSubmit;
            waitInfo.semaphore = ready.Semaphore.As<VkSemaphore>();
            waitInfo.value = ready.Value;
            waitInfo.stageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;

            VkSemaphoreSubmitInfo signalInfo = k_SemaphoreSubmit;
            signalInfo.semaphore = impl.Timeline->Handle().As<VkSemaphore>();
            signalInfo.value = signal_value;
            signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

            const VkCommandBufferSubmitInfo commandInfo
            {
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
                nullptr,
                commands,
                0u
            };

            const VkSubmitInfo2 submit
            {
                VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                nullptr,
                0u,
                waits ? 1u : 0u,
                waits ? &waitInfo : nullptr,
                1u,
                &commandInfo,
                1u,
                &signalInfo,
            };

            const VkResult submitted = vkQueueSubmit2(impl.Queue, 1u, &submit, VK_NULL_HANDLE);

            if (submitted != VK_SUCCESS)
            {
                std::println(stderr,
                             "video::Encoder: vkQueueSubmit2 returned VkResult {}",
                             static_cast<int32_t>(submitted));
                return EncodeError::SubmitFailed;
            }

            return EncodeError::Success;
        }

        FrameKind KindOf(const detail::FramePlan& plan) noexcept
        {
            const bool isIdr = plan.PictureType == STD_VIDEO_H265_PICTURE_TYPE_IDR;
            return isIdr ? FrameKind::Idr : FrameKind::Predicted;
        }
    }
}
