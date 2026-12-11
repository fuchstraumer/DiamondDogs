#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_HEVC_PARAMETERS_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_HEVC_PARAMETERS_HPP
#include "VideoEncodeError.hpp"
#include <cstdint>
#include <vulkan/vulkan_core.h>

// The parts of the encoder that need no device: the config checks against the capabilities, the choices that shape
// the parameter sets, the VPS, SPS and PPS themselves, and the GOP plan of each frame. video_encode_tests covers them.

namespace video
{
    struct EncoderConfig;
}

namespace video::detail
{
    /** @brief The capabilities of the HEVC encode profile, as vkGetPhysicalDeviceVideoCapabilitiesKHR returned them.
     *  The pNext members are not read. */
    struct HevcCapabilities
    {
        VkVideoCapabilitiesKHR Video;
        VkVideoEncodeCapabilitiesKHR Encode;
        VkVideoEncodeH265CapabilitiesKHR H265;
    };

    /** @brief What the encoder chose for one config on one device. */
    struct HevcChoices
    {
        int32_t CodedWidth{ 0 };
        int32_t CodedHeight{ 0 };
        int32_t Log2CtbSize{ 0 };
        int32_t Log2MinCodingBlockSize{ 0 };
        int32_t Log2MinTransformSize{ 0 };
        int32_t Log2MaxTransformSize{ 0 };
        StdVideoH265LevelIdc Level{ STD_VIDEO_H265_LEVEL_IDC_INVALID };
        /** @brief 1 for IntraOnly (the picture being reconstructed), 2 for IntraPredicted (and the reference). */
        int32_t DpbSlots{ 0 };
        int32_t ActiveReferences{ 0 };
        bool SampleAdaptiveOffset{ false };
        bool SignDataHiding{ false };
        bool CuQpDelta{ false };
        VkVideoEncodeRateControlModeFlagBitsKHR RateControlMode{ VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DEFAULT_KHR };
    };

    /** @brief Checks `config` against the capabilities and makes the choices. Fails with the first config value that the
     *  device cannot encode. */
    [[nodiscard]] EncodeResult<HevcChoices> ChooseHevcParameters(const EncoderConfig& config, const HevcCapabilities& capabilities) noexcept;

    /** @brief Returns the lowest Main tier level whose picture size, dimension and luma sample rate limits (ITU-T H.265
     *  Table A.8) hold the picture, or STD_VIDEO_H265_LEVEL_IDC_INVALID when none does. */
    [[nodiscard]] StdVideoH265LevelIdc ChooseLevel(int32_t width, int32_t height, int32_t frame_rate_numerator, int32_t frame_rate_denominator) noexcept;

    /** @brief Returns the level times ten (51 for level 5.1), or 0 for an invalid level. */
    [[nodiscard]] int32_t LevelTimesTen(StdVideoH265LevelIdc level) noexcept;

    /** @brief The VPS, SPS and PPS, and the structs that they point to. The pointers refer to members, so the object is
     *  neither copied nor moved. */
    struct HevcParameterSets
    {
        HevcParameterSets(const EncoderConfig& config, const HevcChoices& choices) noexcept;
        HevcParameterSets(const HevcParameterSets&) = delete;
        HevcParameterSets& operator=(const HevcParameterSets&) = delete;

        StdVideoH265ProfileTierLevel ProfileTierLevel{};
        StdVideoH265DecPicBufMgr DecPicBufMgr{};
        StdVideoH265SequenceParameterSetVui Vui{};
        StdVideoH265VideoParameterSet Vps{};
        StdVideoH265SequenceParameterSet Sps{};
        StdVideoH265PictureParameterSet Pps{};
    };

    /** @brief The coding decisions of one frame. A slot is a DPB slot index, and -1 means none. */
    struct FramePlan
    {
        StdVideoH265PictureType PictureType{ STD_VIDEO_H265_PICTURE_TYPE_INVALID };
        int32_t PicOrderCount{ 0 };
        int32_t SetupSlot{ -1 };
        int32_t ReferenceSlot{ -1 };
        int32_t ReferencePicOrderCount{ 0 };
        /** @brief The frames from this one to the end of its GOP, this one included, for the rate control hint. */
        int32_t FramesLeftInGop{ 0 };
    };

    /** @brief Plans frame `frame_index` (0 is the first frame of the stream). IntraOnly: every frame is IDR with POC 0,
     *  reconstructed into slot 0 and never referenced. IntraPredicted: each GOP starts with an IDR frame, and every frame reconstructs into slot
     *  `frame_index mod 2`, so that a P frame references the other slot, which holds the frame before it. */
    [[nodiscard]] FramePlan PlanFrame(const EncoderConfig& config, int64_t frame_index) noexcept;
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_HEVC_PARAMETERS_HPP
