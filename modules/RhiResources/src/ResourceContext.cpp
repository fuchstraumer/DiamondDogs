#include "ResourceContext.hpp"
#include "FutureTable.hpp"
#include "ResourceContextImpl.hpp"
#include "RhiResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceMessageTypesInternal.hpp"
#include "ResourceTypes.hpp"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>

namespace
{
    /** @brief Allocates the future for a copy between existing resources and pushes the message. A full table pushes nothing. */
    [[nodiscard]] rhi::OperationFuture PushCopyContents(
        ResourceContextImpl& impl,
        CopyResourceContentsMessage&& message,
        std::span<const rhi::TransferWait> waits);
    /** @brief Fails the future on the calling thread, with no message, when there are more waits than a message holds.
     *  Returns true when it did. The slot is still owned by this thread, so no one else writes it. */
    [[nodiscard]] bool RefuseTooManyWaits(ResourceContextImpl& impl, int32_t slot, std::span<const rhi::TransferWait> waits);
    /** @brief Fails the future with InvalidRegion on the calling thread, with no message, when a region call has no
     *  region or more than k_MaxTransferRegions. Returns true when it did. */
    [[nodiscard]] bool RefuseBadRegionCount(ResourceContextImpl& impl, int32_t slot, int64_t region_count);
    /** @brief Returns true when the set has 1 to k_MaxTransferSetOps ops and rising range ends, with at least one op in
     *  each range, the last one being the op count. */
    [[nodiscard]] bool TransferSetShapeIsValid(const TransferSetDesc& set) noexcept;
    /** @brief Fails the future with InvalidTransferSet on the calling thread, with no message, when the shape of the set
     *  is not valid. Returns true when it did. */
    [[nodiscard]] bool RefuseBadTransferSet(ResourceContextImpl& impl, int32_t slot, const TransferSetDesc& set);
    [[nodiscard]] TransferWaitSet MakeWaitSet(std::span<const rhi::TransferWait> waits) noexcept;
    /** @brief Waits for each future in turn, with one deadline for all of them. */
    template<typename Future>
    [[nodiscard]] rhi::FutureState WaitForAll(const ResourceContext& context, std::span<const Future> futures, uint64_t timeout_ns);
}

std::string_view ToString(ResourceContextError error) noexcept
{
    switch (error)
    {
    case ResourceContextError::Invalid:
        return "Invalid";
    case ResourceContextError::Success:
        return "Success";
    case ResourceContextError::AlreadyInitialized:
        return "AlreadyInitialized";
    case ResourceContextError::InvalidCreateInfo:
        return "InvalidCreateInfo";
    case ResourceContextError::AllocatorCreationFailed:
        return "AllocatorCreationFailed";
    case ResourceContextError::TransferSetupFailed:
        return "TransferSetupFailed";
    case ResourceContextError::DescriptorTableUnsupported:
        return "DescriptorTableUnsupported";
    case ResourceContextError::DescriptorTableFailed:
        return "DescriptorTableFailed";
    }

    return "Unknown ResourceContextError";
}

ResourceContext::ResourceContext()
{
    impl = std::make_unique<ResourceContextImpl>();
}

ResourceContext::~ResourceContext()
{
    // fixed: the destructor did nothing, so the worker threads were still joinable when impl was destroyed (std::terminate)
    impl->Destroy();
}

ResourceContextError ResourceContext::Initialize(const ResourceContextCreateInfo& create_info)
{
    const ResourceContextError constructed = impl->Construct(create_info);

    if (constructed != ResourceContextError::Success)
    {
        return constructed;
    }

    const ResourceContextError opened = impl->OpenDescriptorTable(*this);

    if (opened != ResourceContextError::Success)
    {
        impl->Destroy();
    }

    return opened;
}

// every call allocates its future first. a full table gives a future that is already Failed, and then the call sends
// no message, because no slot exists for the worker to write

rhi::ResourceFuture<GraphicsResource> ResourceContext::CreateBuffer(
    const BufferCreateInfo& create_info,
    std::span<const RhiBufferResourceData> initial_data)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    CreateBufferMessage message = MakeCreateBufferMessage(create_info, slot);

    if (!initial_data.empty())
    {
        message.InitialData = InternalResourceDataContainer(initial_data);
    }

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CreateImage(const ImageCreateInfo& create_info)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    CreateImageMessage message = MakeCreateImageMessage(create_info, slot);

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CreateImage(
    const ImageCreateInfo& create_info,
    std::span<const RhiImageResourceData> initial_data,
    ImageUsageBits usage_after_upload)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    CreateImageMessage message = MakeCreateImageMessage(create_info, slot);
    message.UsageAfterUpload = usage_after_upload;

    if (!initial_data.empty())
    {
        message.InitialData = InternalResourceDataContainer(initial_data);
    }

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CreateSampler(const SamplerCreateInfo& create_info)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    CreateSamplerMessage message;
    message.SamplerInfo = create_info;
    message.Name = DebugName(create_info.Name);
    message.SamplerInfo.Name = {};
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::ReferenceResource(GraphicsResource resource)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    ReferenceResourceMessage message;
    message.Resource = resource;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CreateImageView(GraphicsResource image, const ImageViewCreateInfo& view_info)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    CreateImageViewMessage message;
    message.Image = image;
    message.ViewInfo = view_info;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::SetBufferData(
    GraphicsResource buffer,
    std::span<const RhiBufferResourceData> data,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    SetBufferDataMessage message(buffer, data);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::SetImageData(
    GraphicsResource image,
    rhi::ImageUsageTransition usage,
    std::span<const RhiImageResourceData> data,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    SetImageDataMessage message(image, data);
    message.Usage = usage;
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::FillBuffer(
    GraphicsResource buffer,
    uint32_t value,
    size_t offset,
    size_t size,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    FillResourceMessage message;
    message.Resource = buffer;
    message.Value = value;
    message.Offset = offset;
    message.Size = size;
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<void*> ResourceContext::MapBuffer(
    GraphicsResource buffer,
    size_t size,
    size_t offset)
{
    rhi::ResourceFuture<void*> future = impl->Futures().AllocatePointer();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    MapResourceMessage message;
    message.Resource = buffer;
    message.Size = size;
    message.Offset = offset;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::UnmapBuffer(
    GraphicsResource buffer,
    size_t size,
    size_t offset)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    UnmapResourceMessage message;
    message.Resource = buffer;
    message.Size = size;
    message.Offset = offset;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

void ResourceContext::MapBuffers(
    std::span<const BufferMapRange> ranges,
    std::span<rhi::ResourceFuture<void*>> out_maps)
{
    rhi::FutureTable& futures = impl->Futures();
    const bool sizesMatch = ranges.size() == out_maps.size();
    MapBuffersMessage message;
    message.Maps.reserve(sizesMatch ? ranges.size() : 0u);

    for (auto&& [index, map] : std::views::enumerate(out_maps))
    {
        map = futures.AllocatePointer();
        const int32_t slot = rhi::FutureTable::SlotOf(map);

        if (rhi::FutureTable::IsFullTableSlot(slot))
        {
            continue;
        }

        if (!sizesMatch)
        {
            futures.Fail(slot, rhi::ResourceError::InvalidRegion);
            continue;
        }

        const BufferMapRange& range = ranges[index];
        message.Maps.push_back(MapResourceMessage{ range.Buffer, range.Size, range.Offset, slot });
    }

    if (message.Maps.empty())
    {
        return;
    }

    impl->PushMessage(std::move(message));
}

rhi::OperationFuture ResourceContext::UnmapBuffers(std::span<const BufferMapRange> ranges)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    UnmapBuffersMessage message;
    message.Ranges.assign(ranges.begin(), ranges.end());
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CopyBuffer(
    GraphicsResource src,
    bool copy_contents,
    std::span<const rhi::TransferWait> waits)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceMessage message;
    message.SourceResource = src;
    message.SourceIsImage = false;
    message.CopyContents = copy_contents;
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::ResourceFuture<GraphicsResource> ResourceContext::CopyImage(
    GraphicsResource src,
    rhi::ImageUsageTransition src_usage,
    ImageUsageBits copy_usage_after,
    std::span<const rhi::TransferWait> waits)
{
    rhi::ResourceFuture<GraphicsResource> future = impl->Futures().AllocateResource();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceMessage message;
    message.SourceResource = src;
    message.SourceIsImage = true;
    message.SourceUsage = src_usage;
    message.CopyUsageAfter = copy_usage_after;
    message.CopyContents = true;
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::CopyBufferContents(
    GraphicsResource src,
    GraphicsResource dst,
    std::span<const rhi::TransferWait> waits)
{
    CopyResourceContentsMessage message;
    message.Kind = CopyKind::BufferToBuffer;
    message.SourceResource = src;
    message.DestinationResource = dst;

    return PushCopyContents(*impl, std::move(message), waits);
}

rhi::OperationFuture ResourceContext::CopyBufferRegions(
    GraphicsResource src,
    GraphicsResource dst,
    std::span<const BufferCopyRegion> regions,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseBadRegionCount(*impl, slot, std::ssize(regions)))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceContentsMessage message;
    message.Kind = CopyKind::BufferToBuffer;
    message.SourceResource = src;
    message.DestinationResource = dst;
    message.Regions = CopyRegionBlock(regions);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::CopyBufferToImageRegions(
    GraphicsResource buffer,
    GraphicsResource image,
    rhi::ImageUsageTransition image_usage,
    std::span<const BufferImageRegion> regions,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseBadRegionCount(*impl, slot, std::ssize(regions)))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceContentsMessage message;
    message.Kind = CopyKind::BufferToImage;
    message.SourceResource = buffer;
    message.DestinationResource = image;
    message.DestinationUsage = image_usage;
    message.BufferImageRegions = BufferImageRegionBlock(regions);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::CopyImageToBufferRegions(
    GraphicsResource image,
    rhi::ImageUsageTransition image_usage,
    GraphicsResource buffer,
    std::span<const BufferImageRegion> regions,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseBadRegionCount(*impl, slot, std::ssize(regions)))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceContentsMessage message;
    message.Kind = CopyKind::ImageToBuffer;
    message.SourceResource = image;
    message.SourceUsage = image_usage;
    message.DestinationResource = buffer;
    message.BufferImageRegions = BufferImageRegionBlock(regions);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::CopyImageRegions(
    GraphicsResource src,
    rhi::ImageUsageTransition src_usage,
    GraphicsResource dst,
    rhi::ImageUsageTransition dst_usage,
    std::span<const ImageCopyRegion> regions,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseBadRegionCount(*impl, slot, std::ssize(regions)))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    CopyResourceContentsMessage message;
    message.Kind = CopyKind::ImageToImage;
    message.SourceResource = src;
    message.SourceUsage = src_usage;
    message.DestinationResource = dst;
    message.DestinationUsage = dst_usage;
    message.ImageCopyRegions = ImageCopyRegionBlock(regions);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::CopyImageToBuffer(
    GraphicsResource image,
    rhi::ImageUsageTransition image_usage,
    GraphicsResource buffer,
    std::span<const rhi::TransferWait> waits)
{
    CopyResourceContentsMessage message;
    message.Kind = CopyKind::ImageToBuffer;
    message.SourceResource = image;
    message.SourceUsage = image_usage;
    message.DestinationResource = buffer;

    return PushCopyContents(*impl, std::move(message), waits);
}

rhi::OperationFuture ResourceContext::CopyBufferToImage(
    GraphicsResource buffer,
    GraphicsResource image,
    rhi::ImageUsageTransition image_usage,
    std::span<const rhi::TransferWait> waits)
{
    CopyResourceContentsMessage message;
    message.Kind = CopyKind::BufferToImage;
    message.SourceResource = buffer;
    message.DestinationResource = image;
    message.DestinationUsage = image_usage;

    return PushCopyContents(*impl, std::move(message), waits);
}

rhi::OperationFuture ResourceContext::CopyImageContents(
    GraphicsResource src,
    rhi::ImageUsageTransition src_usage,
    GraphicsResource dst,
    rhi::ImageUsageTransition dst_usage,
    std::span<const rhi::TransferWait> waits)
{
    CopyResourceContentsMessage message;
    message.Kind = CopyKind::ImageToImage;
    message.SourceResource = src;
    message.SourceUsage = src_usage;
    message.DestinationResource = dst;
    message.DestinationUsage = dst_usage;

    return PushCopyContents(*impl, std::move(message), waits);
}

rhi::OperationFuture ResourceContext::SubmitTransferSet(
    const TransferSetDesc& set,
    std::span<const rhi::TransferWait> waits)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    if (RefuseTooManyWaits(*impl, slot, waits))
    {
        return future;
    }

    if (RefuseBadTransferSet(*impl, slot, set))
    {
        return future;
    }

    // two allocations for the whole set: the ops and range ends, and the data
    TransferSetMessage message;
    message.Set = TransferSetBlock(set.Ops, set.RangeEnds);
    message.Data = ByteBlock(set.Data);
    message.Waits = MakeWaitSet(waits);
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::DestroyResource(
    GraphicsResource resource)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    DestroyResourceMessage message;
    message.Resource = resource;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::DestroyResource(
    GraphicsResource resource,
    rhi::GpuWait after)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    DestroyResourceMessage message;
    message.Resource = resource;
    message.After = rhi::TransferWait{ after.Semaphore, after.Value };
    message.HasAfter = true;
    message.Future = slot;

    impl->PushMessage(std::move(message));
    return future;
}

rhi::OperationFuture ResourceContext::RegisterConsumerTimeline(rhi::TimelineSemaphoreHandle timeline)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    impl->PushMessage(RegisterConsumerTimelineMessage{ timeline.Get(), slot });
    return future;
}

rhi::OperationFuture ResourceContext::UnregisterConsumerTimeline(rhi::TimelineSemaphoreHandle timeline)
{
    rhi::OperationFuture future = impl->Futures().AllocateOperation();
    const int32_t slot = rhi::FutureTable::SlotOf(future);
    if (rhi::FutureTable::IsFullTableSlot(slot))
    {
        return future;
    }

    impl->PushMessage(UnregisterConsumerTimelineMessage{ timeline.Get(), slot });
    return future;
}

void ResourceContext::Tick(std::span<const ConsumerTimelineValue> pending_values)
{
    Tick(pending_values, k_NoUploadTimeSlice);
}

void ResourceContext::Tick(std::span<const ConsumerTimelineValue> pending_values,
                           std::chrono::nanoseconds upload_time_slice)
{
    TickMessage message;
    const size_t count = std::min(pending_values.size(), message.Points.size());

    for (size_t i = 0; i < count; ++i)
    {
        message.Points[i] = ConsumerTimelinePoint{ pending_values[i].Timeline.Get(), pending_values[i].PendingValue };
    }

    message.Count = static_cast<int32_t>(count);
    message.UploadTimeSlice = upload_time_slice;
    impl->PushMessage(std::move(message));
}

rhi::FutureState ResourceContext::Wait(const rhi::OperationFuture& future, uint64_t timeout_ns) const
{
    // the future's own table, so that a future of another context still waits correctly
    const rhi::FutureTable* table = rhi::FutureTable::TableOf(future);
    if (table == nullptr)
    {
        return rhi::FutureState::Invalid;
    }

    return table->Wait(rhi::FutureTable::SlotOf(future), timeout_ns);
}

rhi::FutureState ResourceContext::WaitAll(std::span<const rhi::OperationFuture> futures, uint64_t timeout_ns) const
{
    return WaitForAll(*this, futures, timeout_ns);
}

rhi::FutureState ResourceContext::WaitAll(std::span<const rhi::ResourceFuture<void*>> futures, uint64_t timeout_ns) const
{
    return WaitForAll(*this, futures, timeout_ns);
}

ResourceContextCounters ResourceContext::Counters() const noexcept
{
    return impl->Counters();
}

MemoryBudgetSnapshot ResourceContext::MemoryBudgets() const noexcept
{
    return impl->MemoryBudgets();
}

bool ResourceContext::DeviceAddressesEnabled() const noexcept
{
    return impl->DeviceAddressesEnabled();
}

bool ResourceContext::DescriptorTableEnabled() const noexcept
{
    return impl->DescriptorTableEnabled();
}

BindlessHandle ResourceContext::SampledHandle(const GraphicsResource& resource) const noexcept
{
    return BindlessHandle{ .Index = resource.ViewSlot };
}

BindlessHandle ResourceContext::StorageHandle(const GraphicsResource& resource) const noexcept
{
    return BindlessHandle{ .Index = impl->FirstStorageDescriptor() + resource.ViewSlot };
}

BindlessHandle ResourceContext::SamplerHandle(const GraphicsResource& resource) const noexcept
{
    return BindlessHandle{ .Index = resource.SamplerSlot };
}

namespace
{
    rhi::OperationFuture PushCopyContents(
        ResourceContextImpl& impl,
        CopyResourceContentsMessage&& message,
        std::span<const rhi::TransferWait> waits)
    {
        rhi::OperationFuture future = impl.Futures().AllocateOperation();
        const int32_t slot = rhi::FutureTable::SlotOf(future);
        if (rhi::FutureTable::IsFullTableSlot(slot))
        {
            return future;
        }

        if (RefuseTooManyWaits(impl, slot, waits))
        {
            return future;
        }

        message.Waits = MakeWaitSet(waits);
        message.Future = slot;

        impl.PushMessage(std::move(message));
        return future;
    }

    bool RefuseTooManyWaits(ResourceContextImpl& impl, int32_t slot, std::span<const rhi::TransferWait> waits)
    {
        if (std::ssize(waits) <= rhi::k_MaxTransferWaits)
        {
            return false;
        }

        impl.Futures().Fail(slot, rhi::ResourceError::TooManyWaits);
        return true;
    }

    bool RefuseBadRegionCount(ResourceContextImpl& impl, int32_t slot, int64_t region_count)
    {
        const bool regionCountIsValid = region_count > 0 && region_count <= k_MaxTransferRegions;
        if (regionCountIsValid)
        {
            return false;
        }

        impl.Futures().Fail(slot, rhi::ResourceError::InvalidRegion);
        return true;
    }

    bool TransferSetShapeIsValid(const TransferSetDesc& set) noexcept
    {
        const int64_t opCount = std::ssize(set.Ops);
        if (opCount <= 0 || opCount > k_MaxTransferSetOps || set.RangeEnds.empty())
        {
            return false;
        }

        // every range has an op, so its end is above the end before it. the ends cannot pass the op count
        int32_t previousEnd = 0;
        for (const int32_t rangeEnd : set.RangeEnds)
        {
            if (rangeEnd <= previousEnd || rangeEnd > opCount)
            {
                return false;
            }

            previousEnd = rangeEnd;
        }

        return previousEnd == opCount;
    }

    bool RefuseBadTransferSet(ResourceContextImpl& impl, int32_t slot, const TransferSetDesc& set)
    {
        if (TransferSetShapeIsValid(set))
        {
            return false;
        }

        impl.Futures().Fail(slot, rhi::ResourceError::InvalidTransferSet);
        return true;
    }

    TransferWaitSet MakeWaitSet(std::span<const rhi::TransferWait> waits) noexcept
    {
        TransferWaitSet result;
        result.Count = static_cast<int32_t>(waits.size());
        std::ranges::copy(waits, result.Items.begin());
        return result;
    }

    template<typename Future>
    rhi::FutureState WaitForAll(const ResourceContext& context, std::span<const Future> futures, uint64_t timeout_ns)
    {
        using Clock = std::chrono::steady_clock;
        const Clock::time_point startTime = Clock::now();
        rhi::FutureState result = rhi::FutureState::Complete;

        for (const Future& future : futures)
        {
            uint64_t remainingNs = timeout_ns;

            if (timeout_ns != rhi::k_WaitForever)
            {
                const int64_t elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - startTime).count();
                remainingNs = std::cmp_greater_equal(elapsedNs, timeout_ns) ? 0u : timeout_ns - static_cast<uint64_t>(elapsedNs);
            }

            // a failure does not end the loop: the caller may reuse the buffers once this returns
            const rhi::FutureState state = context.Wait(future, remainingNs);

            if (state == rhi::FutureState::Failed || result == rhi::FutureState::Complete)
            {
                result = state;
            }
        }

        return result;
    }
}
