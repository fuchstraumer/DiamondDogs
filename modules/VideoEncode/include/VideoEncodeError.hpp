#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_ERROR_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_ERROR_HPP
#include <cstdint>
#include <expected>
#include <string_view>

namespace video
{
    /** @brief Why a video encode call failed. */
    enum class EncodeError : uint8_t
    {
        Invalid = 0,
        Success,
        /** @brief The device has no HEVC encode queue: the Wanted needs were declined, or no family has the operation. */
        NoEncodeQueue,
        /** @brief A config value is out of its range: a size, a frame rate, a GOP length, a slot count or a queue index. */
        InvalidConfig,
        /** @brief The device does not support the HEVC Main 4:2:0 8-bit encode profile. */
        ProfileUnsupported,
        /** @brief The coded extent is outside the profile's minimum and maximum coded extent. */
        ExtentUnsupported,
        /** @brief The size and frame rate need a higher HEVC level than the device encodes. */
        LevelUnsupported,
        /** @brief NV12 is not a source or reference format of the profile, or its planes have no storage support. */
        FormatUnsupported,
        /** @brief The device does not have the rate control mode. */
        RateControlUnsupported,
        /** @brief ConstantQp is outside the device's QP range. */
        QpOutOfRange,
        /** @brief QualityLevel is not less than the device's quality level count. */
        QualityLevelOutOfRange,
        /** @brief IntraPredicted needs two DPB slots, one active reference and separate reference images. */
        ReferencesUnsupported,
        SessionCreationFailed,
        SessionMemoryFailed,
        ParametersCreationFailed,
        /** @brief vkGetEncodedVideoSessionParametersKHR did not return the VPS, SPS and PPS. */
        HeaderReadbackFailed,
        /** @brief ResourceContext failed to make a source image, a DPB image, a view or a bitstream buffer. */
        ResourceCreationFailed,
        /** @brief Making the command pool, the command buffers, the query pool or the timeline failed. */
        CommandSetupFailed,
        /** @brief The slot is not the one that NextSource returned for this frame. */
        WrongSourceSlot,
        SubmitFailed,
        /** @brief A wait for the encode timeline timed out, or the device was lost. */
        WaitFailed,
        /** @brief A frame did not fit in its bitstream buffer. */
        BitstreamOverflow,
        /** @brief The encode feedback query reported a failed encode. */
        EncodeFailed,
        /** @brief The bitstream sink failed to write. */
        SinkFailed,
    };

    template<typename T>
    using EncodeResult = std::expected<T, EncodeError>;

    [[nodiscard]] std::string_view ToString(EncodeError error) noexcept;
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_ERROR_HPP
