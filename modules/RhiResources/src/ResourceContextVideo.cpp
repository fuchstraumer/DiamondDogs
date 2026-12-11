#include "ResourceContextVideo.hpp"
#include "FutureTable.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextImpl.hpp"
#include "ResourceFuture.hpp"
#include "ResourceMessageTypesInternal.hpp"
#include "ResourceTypes.hpp"
#include <cstdint>
#include <utility>

namespace rhi::video
{
    ResourceFuture<GraphicsResource> CreateVideoImage(ResourceContext& context, const ImageCreateInfo& create_info, const VkVideoProfileListInfoKHR& profiles)
    {
        ResourceContextImpl& impl = *context.impl;
        ResourceFuture<GraphicsResource> future = impl.Futures().AllocateResource();
        const int32_t slot = FutureTable::SlotOf(future);
        if (FutureTable::IsFullTableSlot(slot))
        {
            return future;
        }

        CreateVideoImageMessage message;
        message.Create = MakeCreateImageMessage(create_info, slot);
        message.Profiles = &profiles;

        impl.PushMessage(std::move(message));
        return future;
    }

    ResourceFuture<GraphicsResource> CreateVideoBuffer(ResourceContext& context, const BufferCreateInfo& create_info, const VkVideoProfileListInfoKHR& profiles)
    {
        ResourceContextImpl& impl = *context.impl;
        ResourceFuture<GraphicsResource> future = impl.Futures().AllocateResource();
        const int32_t slot = FutureTable::SlotOf(future);
        if (FutureTable::IsFullTableSlot(slot))
        {
            return future;
        }

        CreateVideoBufferMessage message;
        message.Create = MakeCreateBufferMessage(create_info, slot);
        message.Profiles = &profiles;

        impl.PushMessage(std::move(message));
        return future;
    }
}
