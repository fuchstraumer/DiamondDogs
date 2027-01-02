#pragma once
#ifndef RESOURCE_CONTEXT_IMPL_HPP
#define RESOURCE_CONTEXT_IMPL_HPP
#include "DescriptorTable.hpp"
#include "RhiResourceFlags.hpp"
#include "ResourceTypes.hpp"
#include "FutureTable.hpp"
#include "ResourceFuture.hpp"
#include "ResourceMessageTypesInternal.hpp"
#include "TransferSystemMessagesInternal.hpp"
#include "TransferSystem.hpp"
#include "containers/mwsrQueue.hpp"
#include <array>
#include <atomic>
#include <expected>
#include <span>
#include <string_view>
#include <thread>
#include <vector>

#include <cstdint>
#include <vulkan/vulkan_core.h>
#include <vk_mem_alloc.h>
#include <entt/entity/registry.hpp>

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnrvo"
#endif
#include "entt/entity/fwd.hpp"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

class ResourceContext;
struct ResourceContextCreateInfo;
struct ResourceContextCounters;
struct MemoryBudgetSnapshot;
enum class ResourceContextError : uint8_t;

namespace rhi
{
    class Device;
    struct ImageViewPlan;
}

namespace rhi::bindless
{
    struct DescriptorTable;
}

class ResourceContextImpl
{
public:

    [[nodiscard]] ResourceContextError Construct(const ResourceContextCreateInfo& create_info);
    void Destroy();

    /** @brief Adds a message - using by-value since we will always be moving this data */
    void PushMessage(ResourceMessagePayloadType message);
    void SetExitWorker();
    void StartWorker();

    /** @brief Returns the future table. ResourceContext allocates a future from it for every call. */
    [[nodiscard]] rhi::FutureTable& Futures() noexcept;
    [[nodiscard]] ResourceContextCounters Counters() const noexcept;
    /** @brief Returns the budget that the last Tick published. Reads only atomics. */
    [[nodiscard]] MemoryBudgetSnapshot MemoryBudgets() const noexcept;

    /** @brief Returns the logical device. Valid from Construct on. */
    [[nodiscard]] VkDevice VulkanDevice() const noexcept;
    [[nodiscard]] bool DeviceAddressesEnabled() const noexcept;
    /** @brief Makes the filler textures with the public calls of `context`, which owns this object, and opens the table.
     *  Blocks until their uploads are done. Does nothing when the table is off. */
    [[nodiscard]] ResourceContextError OpenDescriptorTable(ResourceContext& context);
    [[nodiscard]] bool DescriptorTableEnabled() const noexcept;
    [[nodiscard]] uint32_t FirstStorageDescriptor() const noexcept;
    [[nodiscard]] rhi::bindless::DescriptorTable BindlessTable() const noexcept;
    /** @brief Returns the queue families that every resource is shared across. Fixed by Construct, so any thread can
     *  read it. */
    [[nodiscard]] std::span<const uint32_t> QueueFamilies() const noexcept;

private:

    struct ResourceFlags
    {
        ResourceType Type;
        ResourceCreationFlags Flags;
        ResourceDomain Domain;
    };

    // counts the vmaMapMemory calls that MapBuffer made and UnmapBuffer has not undone, so destroy can undo them.
    // VMA asserts when a mapped allocation is destroyed
    struct UserMapCount
    {
        int32_t Count{ 0 };
    };

    // a heap made by CreateMemoryHeap. PlacementCount is the number of placed resources that are not freed yet: it
    // goes up when one is created and down when its objects are freed, because the GPU can use the memory until then
    struct MemoryHeap
    {
        VkDeviceMemory Memory{ VK_NULL_HANDLE };
        uint32_t MemoryTypeIndex{ 0u };
        uint64_t Size{ 0u };
        int32_t PlacementCount{ 0 };
    };

    // the heap that a placed resource is bound into. the resource owns no VmaAllocation
    struct PlacedIn
    {
        entt::entity Heap{ entt::null };
    };

    // the last ticket of a transfer that reads or writes the entity. a destroy waits for it, queued or in flight
    struct LastTransferTicket
    {
        uint64_t Value{ 0u };
    };

    // a view of an image, as its own entity. the image owns the memory, the view owns only its VkImageView
    struct ViewOf
    {
        entt::entity Image{ entt::null };
    };

    // on an image: the views of it that are not freed yet. goes up when a view is made, and down when a view's objects
    // are freed, because the GPU can use the view until then
    struct ViewCount
    {
        int32_t Count{ 0 };
    };

    // the slots of the descriptor table that the view and the sampler of the entity have. 0 means none
    struct DescriptorSlots
    {
        uint32_t View{ 0u };
        uint32_t Sampler{ 0u };
        MissingShape Shape{ MissingShape::Invalid };
    };

    // a destroyed entity that waits for the GPU. the resolve functions refuse it, so no new work can name it
    struct Retiring
    {
    };

    // CompletedValue is read once per Tick, and for each CheckRetirementsMessage. PendingValue is the highest value the owner reported
    struct ConsumerTimelineSlot
    {
        uint64_t Semaphore{ 0u };
        uint64_t PendingValue{ 0u };
        uint64_t CompletedValue{ 0u };
    };

    // a value of 0 waits for nothing. TimelineValues is indexed like consumerTimelines. AfterSemaphore is a VkSemaphore
    // cast to uint64_t, and the caller of DestroyResource chose it, so it can be a timeline that is not registered
    struct RetiringResource
    {
        entt::entity Entity{ entt::null };
        std::array<uint64_t, k_MaxConsumerTimelines> TimelineValues{};
        uint64_t TransferTicket{ 0u };
        uint64_t AfterSemaphore{ 0u };
        uint64_t AfterValue{ 0u };
        int32_t Future{ -1 };
        // a wait on the destroy timed out, and a debug build printed the reason already
        bool TimeoutReported{ false };
    };

    void processMessages();
    void dispatchMessage(ResourceMessagePayloadType&& message);

    /** @brief Reads the heap budgets from the allocator and stores them in the atomics for MemoryBudgets(). Worker
     *  thread only, because the allocator is externally synchronized. */
    void publishMemoryBudgets();

    // one overload per alternative of ResourceMessagePayloadType, so that a message type without a handler fails to
    // compile instead of being dropped
    void processMessage(CreateBufferMessage&& message);
    void processMessage(CreateImageMessage&& message);
    void processMessage(CreateSamplerMessage&& message);
    void processMessage(CreateMemoryHeapMessage&& message);
    void processMessage(CreatePlacedBufferMessage&& message);
    void processMessage(CreatePlacedImageMessage&& message);
    void processMessage(CreateVideoBufferMessage&& message);
    void processMessage(CreateVideoImageMessage&& message);
    void processMessage(ReferenceResourceMessage&& message);
    void processMessage(CreateImageViewMessage&& message);
    void processMessage(SetBufferDataMessage&& message);
    void processMessage(SetImageDataMessage&& message);
    void processMessage(FillResourceMessage&& message);
    void processMessage(MapResourceMessage&& message);
    void processMessage(UnmapResourceMessage&& message);
    void processMessage(MapBuffersMessage&& message);
    void processMessage(UnmapBuffersMessage&& message);
    void processMessage(CopyResourceMessage&& message);
    void processMessage(CopyResourceContentsMessage&& message);
    void processMessage(TransferSetMessage&& message);
    void processMessage(DestroyResourceMessage&& message);
    void processMessage(ExitWorkerMessage&& message) noexcept;
    void processMessage(TickMessage&& message);
    void processMessage(RegisterConsumerTimelineMessage&& message);
    void processMessage(UnregisterConsumerTimelineMessage&& message);
    void processMessage(TransferProgressMessage&& message) noexcept;
    void processMessage(CheckRetirementsMessage&& message);
    void processMessage(OpenDescriptorTableMessage&& message);

    /** @brief Checks and enqueues a buffer to buffer copy that passed the resolve, wait and usage checks. A message with
     *  no regions is the whole-source copy of CopyBufferContents, and gets its one region here. A message with regions
     *  must pass BufferCopyRegionsAreValid. Fails the future when a check fails. */
    void enqueueBufferCopy(CopyResourceContentsMessage& message, entt::entity src_entity, entt::entity dst_entity);
    /** @brief As enqueueBufferCopy, for an image to image copy. A message with no regions is the copy of every mip level
     *  and layer of CopyImageContents and CopyImage: the images must have the same shape, and the message gets one
     *  region for each mip level. A message with regions must pass ImageCopyRegionsAreValid. */
    void enqueueImageToImageCopy(CopyResourceContentsMessage& message, entt::entity src_entity, entt::entity dst_entity);
    /** @brief As enqueueBufferCopy, for a buffer to image copy. A message with no regions is CopyBufferToImage: it gets
     *  the one region of mip 0, and its buffer size is not checked, as before. */
    void enqueueBufferToImageCopy(CopyResourceContentsMessage& message, entt::entity src_entity, entt::entity dst_entity);
    /** @brief As enqueueBufferToImageCopy, for an image to buffer copy (CopyImageToBuffer). */
    void enqueueImageToBufferCopy(CopyResourceContentsMessage& message, entt::entity src_entity, entt::entity dst_entity);

    // a buffer or an image that a transfer set op reads or writes, once resolved and checked
    struct SetBufferSide
    {
        VkBuffer Handle{ VK_NULL_HANDLE };
        uint64_t Size{ 0u };
    };

    struct SetImageSide
    {
        VkImage Handle{ VK_NULL_HANDLE };
        // every aspect that the format has
        VkImageAspectFlags Aspect{ 0u };
        VkImageLayout BeforeLayout{ VK_IMAGE_LAYOUT_UNDEFINED };
        VkImageLayout AfterLayout{ VK_IMAGE_LAYOUT_UNDEFINED };
        const ImageCreateInfo* Info{ nullptr };
    };

    /** @brief Resolves one op of a transfer set and checks it with the rules of its single call. Returns Success, or the
     *  error of the first check that fails. `data_size` is the size of the set's data, for the upload kinds. */
    [[nodiscard]] rhi::ResourceError resolveTransferSetOp(const TransferSetOp& transfer_op, uint64_t data_size, ResolvedTransferOp& resolved) const;
    /** @brief Resolves a buffer that a set op reads or writes: it must be alive, have the transfer usage for its side, and
     *  a writer must be in device-local memory. Sets are device side only, and host data goes through SetBufferData. */
    [[nodiscard]] std::expected<SetBufferSide, rhi::ResourceError> resolveSetBuffer(const GraphicsResource& resource, bool is_destination) const;
    /** @brief As resolveSetBuffer, for an image. The usages must be valid for the side: `Discard` as `Before` only on a
     *  destination. */
    [[nodiscard]] std::expected<SetImageSide, rhi::ResourceError> resolveSetImage(const GraphicsResource& resource, rhi::ImageUsageTransition usage, bool is_destination) const;
    [[nodiscard]] rhi::ResourceError resolveUploadBufferOp(const TransferSetOp& transfer_op, uint64_t data_size, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveUploadImageOp(const TransferSetOp& transfer_op, uint64_t data_size, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveFillBufferOp(const TransferSetOp& transfer_op, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveCopyBufferOp(const TransferSetOp& transfer_op, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveCopyBufferToImageOp(const TransferSetOp& transfer_op, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveCopyImageToBufferOp(const TransferSetOp& transfer_op, ResolvedTransferOp& resolved) const;
    [[nodiscard]] rhi::ResourceError resolveCopyImageOp(const TransferSetOp& transfer_op, ResolvedTransferOp& resolved) const;

    /** @brief Issues the next ticket, publishes it in the future with the Created state, records it on every entity
     *  the transfer touches, and enqueues the transfer with its waits. The only path into the transfer system. */
    template<typename TransferMessage>
    void enqueueTransfer(TransferMessage&& message, std::span<const entt::entity> touched_entities, const TransferWaitSet& waits);

    /** @brief Destroys every retiring resource whose timelines and transfer ticket have all passed. Cheap when nothing
     *  waits, so the worker calls it after every message. */
    void retireReady();
    [[nodiscard]] bool isReadyToRetire(const RetiringResource& entry, uint64_t completed_ticket) const noexcept;
    /** @brief Reads the counter of each registered consumer timeline once. */
    void readConsumerTimelines() noexcept;
    /** @brief Pushes a CheckRetirementsMessage to the ResourceContextImpl at `worker`. A full queue drops the message: each
     *  message in it makes the worker check the list, and the waiting thread asks again. */
    static void requestRetirementCheck(void* worker, int32_t timed_out_slot) noexcept;
    /** @brief Prints each thing that the destroy with this future still waits for. Prints once for each destroy, and only
     *  in debug builds. */
    void reportTimedOutDestroy(int32_t future_slot);
    /** @brief Reads the counter of the timeline semaphore. Returns true when it is at least `value`. A failed read
     *  returns false. */
    [[nodiscard]] bool timelineReached(uint64_t semaphore, uint64_t value) const noexcept;
    /** @brief Frees the entry's entity and completes its future. An image frees the VkImageView of each of its views first.
     *  An entity that is freed already (a view that went with its image) only completes the future. */
    void retire(RetiringResource& entry);
    /** @brief Returns the view entities of the image. Empty when the image has no view. */
    [[nodiscard]] std::vector<entt::entity> viewsOf(entt::entity image) const;
    /** @brief Returns true when a view of the image has its own retirement entry that waits for a timeline value that the
     *  GPU has not reached. The image's entry waits for it too, because it frees that view. */
    [[nodiscard]] bool viewsStillWaitOnTimelines(entt::entity image) const noexcept;

    /** @brief Returns the entity that `resource` refers to, when that entity is alive, is a buffer, and its buffer
     *  handle matches the one in `resource`. Every message that takes a buffer from a caller resolves it here. */
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> resolveBuffer(const GraphicsResource& resource) const;
    /** @brief Returns the entity that `resource` refers to, when that entity is alive, is an image, and its image
     *  handle matches the one in `resource`. */
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> resolveImage(const GraphicsResource& resource) const;
    /** @brief Returns the entity that `resource` refers to, when it is a buffer, an image, an image view, a heap or a
     *  sampler, and its handle matches. Used by the messages that accept any kind of resource. */
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> resolveResource(const GraphicsResource& resource) const;
    /** @brief Returns the entity that `resource` refers to, when that entity is alive, is an image view, and its view
     *  handle matches the one in `resource`. */
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> resolveView(const GraphicsResource& resource) const;

    /** @brief Returns the entity of the heap that `resource` refers to, when that entity is alive and is a heap, and
     *  its memory handle matches. */
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> resolveHeap(const GraphicsResource& resource) const;

    // what a create adds to the Vulkan create info: the pNext chain (the video profile list, or nothing), and the queue
    // families that the resource is shared across. A plain resource has no chain and the normal families. A video resource
    // has the profile list and the normal families plus the video encode family
    struct CreateChain
    {
        const void* PNext{ nullptr };
        std::span<const uint32_t> Families;
    };

    /** @brief Returns the chain of a plain create: no pNext, and the families that every resource is shared across. */
    [[nodiscard]] CreateChain plainChain() const noexcept;

    /** @brief Creates the entity and every API object that the create info asks for. Leaves the future alone, so that
     *  a copy can follow creation before the future completes. A video usage with no pNext in the chain fails with
     *  InvalidCreateInfo, because Vulkan needs the profile list for it. */
    [[nodiscard]] std::expected<GraphicsResource, rhi::ResourceError> createBufferEntity(const BufferCreateInfo& info, const DebugName& name, const CreateChain& chain);
    [[nodiscard]] std::expected<GraphicsResource, rhi::ResourceError> createImageEntity(const ImageCreateInfo& info, const DebugName& name, const CreateChain& chain);

    // an entity is made in three steps, so that a normal and a placed resource share the first and the last. begin
    // validates the info and adds the registry components. the middle step makes the buffer or image and its memory.
    // finish makes the views and the sampler, and returns the GraphicsResource. a failed finish destroys the entity
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> beginBufferEntity(const BufferCreateInfo& info, const DebugName& name, const CreateChain& chain);
    [[nodiscard]] std::expected<GraphicsResource, rhi::ResourceError> finishBufferEntity(entt::entity entity);
    [[nodiscard]] std::expected<entt::entity, rhi::ResourceError> beginImageEntity(const ImageCreateInfo& info, const DebugName& name, const CreateChain& chain);
    [[nodiscard]] std::expected<GraphicsResource, rhi::ResourceError> finishImageEntity(entt::entity entity);

    /** @brief Makes the buffer or image, binds it into the heap at the offset and adds PlacedIn. Returns
     *  InvalidPlacement, with nothing made, when the placement does not fit. */
    [[nodiscard]] rhi::ResourceError placeBuffer(entt::entity new_entity, const BufferCreateInfo& buffer_info, entt::entity heap_entity, uint64_t offset);
    [[nodiscard]] rhi::ResourceError placeImage(entt::entity new_entity, const ImageCreateInfo& image_info, entt::entity heap_entity, uint64_t offset);
    /** @brief Adds PlacedIn to the entity and counts it in the heap. Used after a bind succeeded. */
    void registerPlacement(entt::entity new_entity, entt::entity heap_entity);

    // each of these names its object after the entity's DebugName component, when the entity has one
    /** @brief Returns the VMA pool for this memory type and priority, and makes it on first use. Returns null for the default
     *  pools: Normal, a device with no memory priority, or a pool that could not be made. */
    [[nodiscard]] VmaPool priorityPool(uint32_t memory_type_index, MemoryPriority priority);
    VkBuffer createBuffer(entt::entity new_entity, const BufferCreateInfo& buffer_info, const CreateChain& chain);
    VkBufferView createBufferView(entt::entity new_entity, const BufferCreateInfo& buffer_info);
    VkImage createImage(entt::entity new_entity, const ImageCreateInfo& image_info, const CreateChain& chain);
    VkImageView createImageView(entt::entity new_entity, const ImageCreateInfo& image_info);
    /** @brief Gives the view a slot, when the table is open and a shader can read the view through a descriptor. Returns
     *  DescriptorTableFull when no slot is free. */
    [[nodiscard]] rhi::ResourceError assignViewSlot(entt::entity entity, VkImageView view, const VkImageViewCreateInfo& view_info, VkImageUsageFlags usage);
    [[nodiscard]] rhi::ResourceError assignSamplerSlot(entt::entity entity, VkSampler sampler);
    /** @brief Writes the slots of the entity into `resource`. */
    void describeSlots(entt::entity entity, GraphicsResource& resource) const;
    VkSampler createSampler(entt::entity new_entity, const SamplerCreateInfo& sampler_info, std::string_view suffix);

    /** @brief Returns Success for a view that is not a plane view. For a plane view, returns UnsupportedUsage when the
     *  plane format lacks a feature that a usage of the view needs (storage on the plane format, for one), or the usage
     *  is one that a plane format never has. */
    [[nodiscard]] rhi::ResourceError checkPlaneViewUsage(const rhi::ImageViewPlan& plan) const;

    /** @brief Returns true when the allocation landed in host-visible memory, so data can be written without the transfer system. */
    [[nodiscard]] bool allocationIsHostVisible(entt::entity entity) const;
    /** @brief Undoes one MapBuffer. Does nothing for a buffer that stays mapped for its lifetime. */
    [[nodiscard]] rhi::ResourceError unmapBuffer(const GraphicsResource& buffer);
    // in case of host-visible buffers (e.g. UBOs and such) we just handle it in the resource context instead of the transfer system
    void setBufferDataHostOnly(entt::entity entity, InternalResourceDataContainer& data_container);
    void enqueueBufferUpload(entt::entity entity, InternalResourceDataContainer&& data, const TransferWaitSet& waits, int32_t future_slot);
    void enqueueImageUpload(const TransferSystemReqImageInfo& image_info, entt::entity entity, InternalResourceDataContainer&& data, const TransferWaitSet& waits, int32_t future_slot);
    [[nodiscard]] TransferSystemReqBufferInfo bufferTransferInfo(entt::entity entity) const;
    /** @brief Returns the image's transfer info. The layouts come from the caller's usages, and the context keeps no
     *  layout state of its own. */
    [[nodiscard]] TransferSystemReqImageInfo imageTransferInfo(entt::entity entity, rhi::ImageUsageTransition usage) const;
    /** @brief Returns the transfer info for an image that no transfer or GPU work has touched: it starts UNDEFINED. */
    [[nodiscard]] TransferSystemReqImageInfo newImageTransferInfo(entt::entity entity, ImageUsageBits usage_after) const;
    void setObjectName(VkObjectType object_type, uint64_t handle, const DebugName& name) const;

    /** @brief Destroys every API object that the entity has, and the entity. Used for destroy messages, for creation
     *  failures part-way through, and for resources still alive at shutdown. */
    void destroyEntityResources(entt::entity entity);

    mwsrQueue<ResourceMessagePayloadType> messageQueue;
    std::thread workerThread;

    // worker thread only
    std::array<ConsumerTimelineSlot, k_MaxConsumerTimelines> consumerTimelines{};
    std::vector<RetiringResource> retiring;
    uint64_t lastIssuedTicket{ 0u };
    bool memoryBudgetExtensionEnabled{ false };
    bool memoryPriorityEnabled{ false };

    // written by the worker with relaxed stores, read by Counters()
    std::atomic<int64_t> messagesProcessed{ 0 };
    std::atomic<int64_t> consumerTimelineReads{ 0 };
    std::atomic<int64_t> resourcesRetired{ 0 };
    std::atomic<int64_t> retirementsPending{ 0 };

    // written by publishMemoryBudgets, read by MemoryBudgets(). the sequence is stored last with release and read first
    // with acquire, so a reader that sees a new sequence reads values that are at least as new. the rest are relaxed
    std::array<std::atomic<uint64_t>, VK_MAX_MEMORY_HEAPS> heapBudgets{};
    std::array<std::atomic<uint64_t>, VK_MAX_MEMORY_HEAPS> heapUsages{};
    std::array<std::atomic<bool>, VK_MAX_MEMORY_HEAPS> heapsAreDeviceLocal{};
    std::atomic<int32_t> memoryHeapCount{ 0 };
    std::atomic<bool> memoryBudgetFromExtension{ false };
    std::atomic<int64_t> memoryBudgetSequence{ 0 };

    VmaAllocator allocatorHandle{ VK_NULL_HANDLE };
    // VMA gives every allocation in its default blocks the priority 0.5, so each other priority needs its own pool
    std::array<VmaPool, VK_MAX_MEMORY_TYPES> lowPriorityPools{};
    std::array<VmaPool, VK_MAX_MEMORY_TYPES> highPriorityPools{};

    // Primarily used to contain our info structures and allocation structures
    entt::registry resourceRegistry;
    // declared before the transfer system, so that it is destroyed after the last thread that writes it
    rhi::FutureTable futures;
    ResourceTransferSystem transferSystem;

    const rhi::Device* device = nullptr;
    // ResourceContext assumes VK_SHARING_MODE_CONCURRENT across these, so that the transfer queue needs no ownership transfers
    std::vector<uint32_t> queueFamilyIndices;
    // the families of a video resource: queueFamilyIndices and the video encode family. Fixed by Construct. Empty when the
    // device made no video encode queue, and a video create fails with UnsupportedUsage then
    std::vector<uint32_t> videoQueueFamilyIndices;
    bool validationEnabled{ false };
    bool deviceAddressesEnabled{ false };
    bool descriptorTableEnabled{ false };
    DescriptorTable descriptorTable;
};


#endif //!RESOURCE_CONTEXT_IMPL_HPP
