#pragma once
#ifndef RESOURCE_MESSAGE_TYPES_INTERNAL_HPP
#define RESOURCE_MESSAGE_TYPES_INTERNAL_HPP
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "containers/SmallVector.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

// declared in the Vulkan headers. the video create messages carry a pointer to it, and no header here needs its fields
struct VkVideoProfileListInfoKHR;

/** @brief A debug name, copied on the calling thread when the message is built. The create infos carry a
 *  `std::string_view`, and the caller's string may be gone by the time the worker reads the message, so we copy it
 *  into this fixed buffer instead of keeping the view. Longer names are truncated. The text is always
 *  null-terminated, because Vulkan's object naming reads a C string. 
 *  @note We don't use SmallVector here, as while that would let us spill to heap for longer names,
 *  it also shortens the length of the string we can store on the stack bc it has an internal wide size
 *  member. 64 bytes is tidy, it fits neatly in a cache line and is sufficient for most debug names
 */
struct DebugName
{
    static constexpr int32_t k_Capacity = 63;

    DebugName() noexcept = default;
    explicit DebugName(std::string_view name) noexcept;

    /** @brief Returns this name followed by `suffix`, truncated to the capacity. Used to name views and samplers
     *  after the resource that owns them. */
    [[nodiscard]] DebugName WithSuffix(std::string_view suffix) const noexcept;
    [[nodiscard]] std::string_view View() const noexcept;
    [[nodiscard]] const char* CString() const noexcept;
    [[nodiscard]] bool Empty() const noexcept;

    std::array<char, k_Capacity> Text{};
    int8_t Length{ 0 };
};

static_assert(sizeof(DebugName) == 64, "DebugName is sized to ~1 cache line");

/** @brief The waits of one transfer call, in a fixed array so that the message needs no allocation. */
struct TransferWaitSet
{
    std::array<rhi::TransferWait, rhi::k_MaxTransferWaits> Items{};
    int32_t Count{ 0 };
};

/** @brief The regions of one copy call, in one heap block. One allocation per call, and none per region. Defined for
 *  the three region types in the source file. */
template<typename Region>
struct RegionBlock
{
    RegionBlock() noexcept = default;
    explicit RegionBlock(std::span<const Region> regions);

    /** @brief Returns the regions. Empty when the block has none. */
    [[nodiscard]] std::span<const Region> View() const noexcept;

    std::unique_ptr<Region[]> Items{ nullptr };
    int32_t Count{ 0 };
};

using CopyRegionBlock = RegionBlock<BufferCopyRegion>;
using BufferImageRegionBlock = RegionBlock<BufferImageRegion>;
using ImageCopyRegionBlock = RegionBlock<ImageCopyRegion>;

// declare extern instantiations of the RegionBlock template for the commonly used region types
// silences warnings about missing template instantiations for the commonly used region types, ensuring that the compiler
// does not generate multiple definitions across translation units.
extern template struct RegionBlock<BufferCopyRegion>;
extern template struct RegionBlock<BufferImageRegion>;
extern template struct RegionBlock<ImageCopyRegion>;

/** @brief The ops and the range ends of one transfer set, in one heap block: the ops first, then the range ends. One
 *  allocation for each set, and none for each op. */
struct TransferSetBlock
{
    TransferSetBlock() noexcept = default;
    TransferSetBlock(std::span<const TransferSetOp> ops, std::span<const int32_t> range_ends);

    [[nodiscard]] std::span<const TransferSetOp> Ops() const noexcept;
    [[nodiscard]] std::span<const int32_t> RangeEnds() const noexcept;

    std::unique_ptr<std::byte[]> Storage{ nullptr };
    int32_t OpCount{ 0 };
    int32_t RangeCount{ 0 };
};

/** @brief A copy of a byte span, in one heap block. A span with no bytes makes no allocation. */
struct ByteBlock
{
    ByteBlock() noexcept = default;
    explicit ByteBlock(std::span<const std::byte> bytes);

    [[nodiscard]] std::span<const std::byte> View() const noexcept;

    std::unique_ptr<std::byte[]> Items{ nullptr };
    uint64_t Size{ 0u };
};

// Users still call functions with the old API on the surface, but we translate to these internal structures
// so that we can place them in the message queue (type erased by being shoved in a variant, effectively). `Future` is
// the index of the call's slot in the context's future table: the handlers write the result there

// Because users just provide pointers to raw data, we need to take a copy of the data so that exiting
// the function once they finish enqueuing the message doesn't invalidate the data right before we use it.
// We'll free this as soon as it's uploaded to the GPU or a staging buffer
struct InternalResourceDataContainer
{

    struct BufferData
    {
        BufferData() noexcept;
        BufferData(const RhiBufferResourceData& data);
        ~BufferData() = default;

        BufferData(const BufferData&) = delete;
        BufferData& operator=(const BufferData&) = delete;

        BufferData(BufferData&& other) noexcept;
        BufferData& operator=(BufferData&& other) noexcept;

        std::unique_ptr<std::byte[]> Data{ nullptr };
        size_t Size{ 0u };
        // the byte offset in the destination buffer where this piece starts
        uint64_t DestinationOffset{ 0u };
    };

    using BufferDataVector = foundation::SmallVector<BufferData, 4>;

    // Images have a bit more metadata, so we need this struct for them
    struct ImageData
    {
        ImageData() noexcept;
        ImageData(const RhiImageResourceData& data);
        ~ImageData() = default;

        ImageData(const ImageData&) = delete;
        ImageData& operator=(const ImageData&) = delete;

        ImageData(ImageData&& other) noexcept;
        ImageData& operator=(ImageData&& other) noexcept;

        std::unique_ptr<std::byte[]> Data{ nullptr };
        // size of the actual image data, not width/height info
        size_t Size{ 0u };
        int32_t Width{ 0 };
        int32_t Height{ 0 };
        // 0 until the worker sets it to the depth of the mip level
        int32_t Depth{ 0 };
        int32_t X{ 0 };
        int32_t Y{ 0 };
        int32_t Z{ 0 };
        int32_t ArrayLayer{ 0 };
        int32_t NumLayers{ 0 };
        int32_t MipLevel{ 0 };
    };

    using ImageDataVector = foundation::SmallVector<ImageData, 4>;

    std::variant<BufferDataVector, ImageDataVector> DataVector;
    std::optional<uint32_t> NumLayers;

    InternalResourceDataContainer(std::span<const RhiBufferResourceData> data);

    InternalResourceDataContainer(std::span<const RhiImageResourceData> data);

    InternalResourceDataContainer() noexcept;
};

// the create infos in these messages always have empty `Name` views: ResourceContext copies the name into `Name`
// on the calling thread, then clears the view, so that no stored create info refers to the caller's string
struct CreateBufferMessage
{
    BufferCreateInfo BufferInfo;
    DebugName Name;
    std::optional<InternalResourceDataContainer> InitialData = std::nullopt;
    int32_t Future{ -1 };
};

// an image with a SamplerInfo becomes a CombinedImageSampler, which replaced
// CreateCombinedImageSamplerMessage
struct CreateImageMessage
{
    ImageCreateInfo ImageInfo;
    DebugName Name;
    std::optional<InternalResourceDataContainer> InitialData = std::nullopt;
    // the usage that the image has after the upload. read only when InitialData has a value
    ImageUsageBits UsageAfterUpload{ ImageUsageBits::Invalid };
    int32_t Future{ -1 };
};

struct CreateSamplerMessage
{
    SamplerCreateInfo SamplerInfo;
    DebugName Name;
    int32_t Future{ -1 };
};

/** @brief Returns the create message with the name copied on the calling thread and the view cleared. Leaves the data
 *  and the usage after upload empty. */
[[nodiscard]] CreateBufferMessage MakeCreateBufferMessage(const BufferCreateInfo& create_info, int32_t future_slot);
/** @brief As MakeCreateBufferMessage, for an image. The sampler takes its name from the image. */
[[nodiscard]] CreateImageMessage MakeCreateImageMessage(const ImageCreateInfo& create_info, int32_t future_slot);

/** @brief Asks for a block of device-local memory. The worker checks both fields. */
struct CreateMemoryHeapMessage
{
    uint64_t Size{ 0u };
    uint32_t MemoryTypeBits{ 0u };
    DebugName Name;
    MemoryPriority Priority{ MemoryPriority::Normal };
    int32_t Future{ -1 };
};

/** @brief A buffer or image that is bound to memory in a heap at an offset, instead of allocating its own. The create
 *  message in it never has initial data. */
struct CreatePlacedBufferMessage
{
    CreateBufferMessage Create;
    GraphicsResource Heap{ GraphicsResource::Null() };
    uint64_t Offset{ 0u };
};

struct CreatePlacedImageMessage
{
    CreateImageMessage Create;
    GraphicsResource Heap{ GraphicsResource::Null() };
    uint64_t Offset{ 0u };
};

/** @brief A buffer that is made with a video profile list in its pNext chain, and shared with the video encode queue
 *  family. The caller owns the profile list and keeps it alive until the future is final. Vulkan only: the WebGPU
 *  backend fails it with UnsupportedUsage. */
struct CreateVideoBufferMessage
{
    CreateBufferMessage Create;
    const VkVideoProfileListInfoKHR* Profiles{ nullptr };
};

struct CreateVideoImageMessage
{
    CreateImageMessage Create;
    const VkVideoProfileListInfoKHR* Profiles{ nullptr };
};

/** @brief Names a live resource with a new future. The worker checks the resource and describes it. */
struct ReferenceResourceMessage
{
    GraphicsResource Resource{ GraphicsResource::Null() };
    int32_t Future{ -1 };
};

/** @brief Asks for a view of a live image. The worker checks the image and the range, the aspect, the format and the
 *  usage of the view. */
struct CreateImageViewMessage
{
    GraphicsResource Image{ GraphicsResource::Null() };
    ImageViewCreateInfo ViewInfo;
    int32_t Future{ -1 };
};

struct SetBufferDataMessage
{
    SetBufferDataMessage() noexcept = default;
    SetBufferDataMessage(GraphicsResource dest_buffer, std::span<const RhiBufferResourceData> data) noexcept;
    SetBufferDataMessage(GraphicsResource dest_buffer,
                         InternalResourceDataContainer&& data,
                         int32_t future_slot) noexcept;
    SetBufferDataMessage(const SetBufferDataMessage&) = delete;
    SetBufferDataMessage& operator=(const SetBufferDataMessage&) = delete;
    SetBufferDataMessage(SetBufferDataMessage&& other) noexcept;
    SetBufferDataMessage& operator=(SetBufferDataMessage&& other) noexcept;

    GraphicsResource DestBuffer{ GraphicsResource::Null() };
    InternalResourceDataContainer Data;
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

struct SetImageDataMessage
{
    SetImageDataMessage() noexcept = default;
    SetImageDataMessage(GraphicsResource dest_image, std::span<const RhiImageResourceData> data) noexcept;
    // for use when transferring rest of work to the transfer system
    SetImageDataMessage(GraphicsResource dest_image,
                        InternalResourceDataContainer&& data,
                        int32_t future_slot) noexcept;
    SetImageDataMessage(const SetImageDataMessage&) = delete;
    SetImageDataMessage& operator=(const SetImageDataMessage&) = delete;
    SetImageDataMessage(SetImageDataMessage&& other) noexcept;
    SetImageDataMessage& operator=(SetImageDataMessage&& other) noexcept;

    GraphicsResource DestImage{ GraphicsResource::Null() };
    InternalResourceDataContainer Data;
    rhi::ImageUsageTransition Usage;
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

struct FillResourceMessage
{
    GraphicsResource Resource{ GraphicsResource::Null() };
    uint32_t Value{ 0 };
    size_t Offset{ 0 };
    size_t Size{ 0 };
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

struct MapResourceMessage
{
    GraphicsResource Resource{ GraphicsResource::Null() };
    size_t Size{ 0 };
    size_t Offset{ 0 };
    int32_t Future{ -1 };
};

struct UnmapResourceMessage
{
    GraphicsResource Resource{ GraphicsResource::Null() };
    size_t Size{ 0 };
    size_t Offset{ 0 };
    int32_t Future{ -1 };
};

// one map for each range, with its own future
struct MapBuffersMessage
{
    std::vector<MapResourceMessage> Maps;
};

struct UnmapBuffersMessage
{
    std::vector<BufferMapRange> Ranges;
    int32_t Future{ -1 };
};

struct CopyResourceMessage
{
    GraphicsResource SourceResource{ GraphicsResource::Null() };
    // CopyBuffer sends false and CopyImage sends true. a source of the other kind fails with WrongResourceKind
    bool SourceIsImage{ false };
    // not copying contents just means using the source like a template I guess
    bool CopyContents = false;
    // read only for an image source with contents
    rhi::ImageUsageTransition SourceUsage;
    ImageUsageBits CopyUsageAfter{ ImageUsageBits::Invalid };
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

// the public call decides the kind. the worker fails with WrongResourceKind when a resource is not of the kind
enum class CopyKind : uint8_t
{
    Invalid = 0,
    BufferToBuffer = 1,
    ImageToBuffer = 2,
    BufferToImage = 3,
    ImageToImage = 4,
};

struct CopyResourceContentsMessage
{
    CopyKind Kind{ CopyKind::Invalid };
    GraphicsResource SourceResource{ GraphicsResource::Null() };
    GraphicsResource DestinationResource{ GraphicsResource::Null() };
    // read only for BufferToBuffer. A block with no regions means the whole source, as CopyBufferContents asks
    CopyRegionBlock Regions;
    // read only for BufferToImage and ImageToBuffer. A block with no regions means the whole-resource copy
    BufferImageRegionBlock BufferImageRegions;
    // read only for ImageToImage. A block with no regions means every mip level and layer
    ImageCopyRegionBlock ImageCopyRegions;
    // each is read only when that side is an image
    rhi::ImageUsageTransition SourceUsage;
    rhi::ImageUsageTransition DestinationUsage;
    // true for the new image of CopyImage: it has no layout yet, so its transfer starts from UNDEFINED
    bool DestinationStartsUndefined{ false };
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

// the set and its data were copied on the calling thread. the shape of the set (op count, range ends) was checked there
struct TransferSetMessage
{
    TransferSetBlock Set;
    ByteBlock Data;
    TransferWaitSet Waits;
    int32_t Future{ -1 };
};

struct DestroyResourceMessage
{
    GraphicsResource Resource{ GraphicsResource::Null() };
    // read only when HasAfter is true: the resource is not freed before the timeline reaches this value
    rhi::TransferWait After;
    bool HasAfter{ false };
    int32_t Future{ -1 };
};

/** @brief Tells the worker thread to return. Shutdown is a message so that the worker can block on the queue instead
 *  of polling a flag. */
struct ExitWorkerMessage
{
};

/** @brief One timeline's pending value, as the owner reported it in Tick. Semaphore is a VkSemaphore cast to uint64_t. */
struct ConsumerTimelinePoint
{
    uint64_t Semaphore{ 0u };
    uint64_t PendingValue{ 0u };
};

/** @brief The handles of the objects that fill the descriptor table. The worker then opens the table. */
struct OpenDescriptorTableMessage
{
    uint64_t MissingFlat{ 0u };
    uint64_t MissingArray{ 0u };
    uint64_t MissingCube{ 0u };
    uint64_t MissingVolume{ 0u };
    uint64_t Pending{ 0u };
    uint64_t Sampler{ 0u };
    int32_t Future{ -1 };
};

/** @brief The owner's per-frame call. Fixed size, so that the message needs no allocation. */
struct TickMessage
{
    std::array<ConsumerTimelinePoint, k_MaxConsumerTimelines> Points{};
    int32_t Count{ 0 };
    std::chrono::nanoseconds UploadTimeSlice{ std::chrono::nanoseconds::max() };
};

struct RegisterConsumerTimelineMessage
{
    uint64_t Semaphore{ 0u };
    int32_t Future{ -1 };
};

struct UnregisterConsumerTimelineMessage
{
    uint64_t Semaphore{ 0u };
    int32_t Future{ -1 };
};

/** @brief Sent by the transfer thread when its completed ticket moves, so that a worker blocked on an empty queue checks
 *  its retirements. It carries nothing: the worker reads the published ticket itself. */
struct TransferProgressMessage
{
};

/** @brief Sent by a thread that waits for the destroy of a retiring resource. The worker reads the consumer timelines and
 *  frees what is ready, so that the wait does not depend on the next Tick. */
struct CheckRetirementsMessage
{
    // the future of a destroy whose wait timed out, so that a debug build prints what it waits for. -1 prints nothing
    int32_t TimedOutFuture{ -1 };
};

using ResourceMessagePayloadType = std::variant<CreateBufferMessage,
                                                CreateImageMessage,
                                                CreateSamplerMessage,
                                                CreateMemoryHeapMessage,
                                                CreatePlacedBufferMessage,
                                                CreatePlacedImageMessage,
                                                CreateVideoBufferMessage,
                                                CreateVideoImageMessage,
                                                ReferenceResourceMessage,
                                                CreateImageViewMessage,
                                                SetBufferDataMessage,
                                                SetImageDataMessage,
                                                FillResourceMessage,
                                                MapResourceMessage,
                                                UnmapResourceMessage,
                                                MapBuffersMessage,
                                                UnmapBuffersMessage,
                                                CopyResourceMessage,
                                                CopyResourceContentsMessage,
                                                TransferSetMessage,
                                                DestroyResourceMessage,
                                                ExitWorkerMessage,
                                                TickMessage,
                                                RegisterConsumerTimelineMessage,
                                                UnregisterConsumerTimelineMessage,
                                                TransferProgressMessage,
                                                CheckRetirementsMessage,
                                                OpenDescriptorTableMessage>;

#endif // RESOURCE_MESSAGE_TYPES_INTERNAL_HPP
