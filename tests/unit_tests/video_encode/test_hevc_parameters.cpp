#include "EncoderConfig.hpp"
#include "HevcParameters.hpp"
#include "VideoEncodeError.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <iterator>
#include <vulkan/vulkan_core.h>

// The encoder's choices with no device: the config checks, the level, the CTB and transform sizes, the coded extent
// and its conformance window, the VUI, and the GOP plan. The capabilities are those that the RTX 4080 reported on
// 2026-11-28 where they matter, and plain values elsewhere.

namespace
{
    [[nodiscard]] video::detail::HevcCapabilities Rtx4080LikeCapabilities() noexcept;
    [[nodiscard]] video::EncoderConfig IntraConfig(int32_t width, int32_t height) noexcept;
    [[nodiscard]] video::EncoderConfig PredictedConfig(int32_t width, int32_t height, int32_t gop_length) noexcept;
}

TEST(HevcParametersTest, FullHdAt60ChoosesLevel41AndTheLargestCtb)
{
    const video::detail::HevcCapabilities capabilities = Rtx4080LikeCapabilities();
    const video::EncodeResult<video::detail::HevcChoices> choices = video::detail::ChooseHevcParameters(IntraConfig(1920, 1080), capabilities);

    ASSERT_TRUE(choices.has_value()) << video::ToString(choices.error());
    EXPECT_EQ(choices->CodedWidth, 1920);
    EXPECT_EQ(choices->CodedHeight, 1080);
    EXPECT_EQ(choices->Log2CtbSize, 6);
    EXPECT_EQ(choices->Log2MinTransformSize, 2);
    EXPECT_EQ(choices->Log2MaxTransformSize, 5);
    EXPECT_EQ(choices->Log2MinCodingBlockSize, 3);
    EXPECT_EQ(choices->Level, STD_VIDEO_H265_LEVEL_IDC_4_1);
    EXPECT_EQ(choices->DpbSlots, 1);
    EXPECT_EQ(choices->ActiveReferences, 1);
    EXPECT_EQ(choices->RateControlMode, VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR);
}

TEST(HevcParametersTest, StackedPlanetFrameNeedsLevel6)
{
    // 4096 x 4096 has 16.7 M luma samples: above the 8.9 M of level 5.x, inside the 35.7 M of level 6
    EXPECT_EQ(video::detail::ChooseLevel(4096, 4096, 30, 1), STD_VIDEO_H265_LEVEL_IDC_6_0);
    EXPECT_EQ(video::detail::LevelTimesTen(STD_VIDEO_H265_LEVEL_IDC_6_0), 60);
    // 1080p at 120 frames per second passes the 133.7 M samples per second of level 4.1
    EXPECT_EQ(video::detail::ChooseLevel(1920, 1080, 120, 1), STD_VIDEO_H265_LEVEL_IDC_5_0);
    EXPECT_EQ(video::detail::ChooseLevel(16384, 16384, 30, 1), STD_VIDEO_H265_LEVEL_IDC_INVALID);
}

TEST(HevcParametersTest, AlignedExtentGetsAConformanceWindow)
{
    video::detail::HevcCapabilities capabilities = Rtx4080LikeCapabilities();
    capabilities.Encode.encodeInputPictureGranularity = VkExtent2D{ 16u, 16u };
    const video::EncoderConfig config = IntraConfig(1918, 1078);

    const video::EncodeResult<video::detail::HevcChoices> choices = video::detail::ChooseHevcParameters(config, capabilities);
    ASSERT_TRUE(choices.has_value()) << video::ToString(choices.error());
    EXPECT_EQ(choices->CodedWidth, 1920);
    EXPECT_EQ(choices->CodedHeight, 1088);

    // the offsets count chroma samples
    const video::detail::HevcParameterSets sets{ config, *choices };
    EXPECT_EQ(sets.Sps.flags.conformance_window_flag, 1u);
    EXPECT_EQ(sets.Sps.conf_win_right_offset, 1u);
    EXPECT_EQ(sets.Sps.conf_win_bottom_offset, 5u);
    EXPECT_EQ(sets.Sps.pic_width_in_luma_samples, 1920u);
}

TEST(HevcParametersTest, RefusesWhatTheDeviceCannotEncode)
{
    const video::detail::HevcCapabilities capabilities = Rtx4080LikeCapabilities();

    EXPECT_EQ(video::detail::ChooseHevcParameters(IntraConfig(1921, 1080), capabilities).error(), video::EncodeError::InvalidConfig);
    EXPECT_EQ(video::detail::ChooseHevcParameters(IntraConfig(16384, 64), capabilities).error(), video::EncodeError::ExtentUnsupported);

    video::EncoderConfig badQp = IntraConfig(1920, 1080);
    badQp.ConstantQp = 52;
    EXPECT_EQ(video::detail::ChooseHevcParameters(badQp, capabilities).error(), video::EncodeError::QpOutOfRange);

    video::EncoderConfig badQuality = IntraConfig(1920, 1080);
    badQuality.QualityLevel = static_cast<int32_t>(capabilities.Encode.maxQualityLevels);
    EXPECT_EQ(video::detail::ChooseHevcParameters(badQuality, capabilities).error(), video::EncodeError::QualityLevelOutOfRange);

    video::EncoderConfig intraWithGop = IntraConfig(1920, 1080);
    intraWithGop.GopLength = 30;
    EXPECT_EQ(video::detail::ChooseHevcParameters(intraWithGop, capabilities).error(), video::EncodeError::InvalidConfig);

    video::detail::HevcCapabilities lowLevel = capabilities;
    lowLevel.H265.maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_5_1;
    EXPECT_EQ(video::detail::ChooseHevcParameters(IntraConfig(4096, 4096), lowLevel).error(), video::EncodeError::LevelUnsupported);

    video::detail::HevcCapabilities noVbr = capabilities;
    noVbr.Encode.rateControlModes = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
    video::EncoderConfig vbr = PredictedConfig(1920, 1080, 30);
    vbr.Rate = video::RateControl::VariableBitrate;
    EXPECT_EQ(video::detail::ChooseHevcParameters(vbr, noVbr).error(), video::EncodeError::RateControlUnsupported);

    video::detail::HevcCapabilities sharedReferences = capabilities;
    sharedReferences.Video.flags = 0u;
    EXPECT_EQ(video::detail::ChooseHevcParameters(PredictedConfig(1920, 1080, 30), sharedReferences).error(), video::EncodeError::ReferencesUnsupported);
}

TEST(HevcParametersTest, PredictedGopUsesTwoSlotsAndOneReference)
{
    const video::EncodeResult<video::detail::HevcChoices> choices = video::detail::ChooseHevcParameters(PredictedConfig(1920, 1080, 30), Rtx4080LikeCapabilities());

    ASSERT_TRUE(choices.has_value()) << video::ToString(choices.error());
    EXPECT_EQ(choices->DpbSlots, 2);
    EXPECT_EQ(choices->ActiveReferences, 1);

    const video::detail::HevcParameterSets sets{ PredictedConfig(1920, 1080, 30), *choices };
    EXPECT_EQ(sets.DecPicBufMgr.max_dec_pic_buffering_minus1[0], 1u);
}

TEST(HevcParametersTest, VuiStatesTheColourAndTheTiming)
{
    video::EncoderConfig config = IntraConfig(1920, 1080);
    config.FrameRateNumerator = 30000;
    config.FrameRateDenominator = 1001;
    const video::EncodeResult<video::detail::HevcChoices> choices = video::detail::ChooseHevcParameters(config, Rtx4080LikeCapabilities());
    ASSERT_TRUE(choices.has_value());

    const video::detail::HevcParameterSets sets{ config, *choices };
    const StdVideoH265SequenceParameterSetVui& vui = sets.Vui;

    EXPECT_EQ(vui.flags.video_signal_type_present_flag, 1u);
    EXPECT_EQ(vui.flags.video_full_range_flag, 0u);
    EXPECT_EQ(vui.colour_primaries, 1u);
    EXPECT_EQ(vui.transfer_characteristics, 13u);
    EXPECT_EQ(vui.matrix_coeffs, 1u);
    EXPECT_EQ(vui.chroma_sample_loc_type_top_field, 1u);
    EXPECT_EQ(vui.vui_num_units_in_tick, 1001u);
    EXPECT_EQ(vui.vui_time_scale, 30000u);

    // every pointer refers to the object's own members
    EXPECT_EQ(sets.Sps.pSequenceParameterSetVui, &sets.Vui);
    EXPECT_EQ(sets.Sps.pProfileTierLevel, &sets.ProfileTierLevel);
    EXPECT_EQ(sets.Vps.pDecPicBufMgr, &sets.DecPicBufMgr);
    EXPECT_EQ(sets.Sps.flags.sample_adaptive_offset_enabled_flag, 1u);
    EXPECT_EQ(sets.Sps.flags.conformance_window_flag, 0u);

    config.Transfer = video::StreamTransfer::Bt709;
    const video::detail::HevcParameterSets bt709{ config, *choices };
    EXPECT_EQ(bt709.Vui.transfer_characteristics, 1u);
}

TEST(HevcParametersTest, IntraOnlyPlanReconstructsIntoSlotZero)
{
    const video::EncoderConfig config = IntraConfig(1920, 1080);

    for (int64_t frame = 0; frame < 4; ++frame)
    {
        const video::detail::FramePlan plan = video::detail::PlanFrame(config, frame);
        EXPECT_EQ(plan.PictureType, STD_VIDEO_H265_PICTURE_TYPE_IDR);
        EXPECT_EQ(plan.PicOrderCount, 0);
        EXPECT_EQ(plan.SetupSlot, 0);
        EXPECT_EQ(plan.ReferenceSlot, -1);
    }

}

TEST(HevcParametersTest, PredictedPlanAlternatesSlotsAndRestartsAtEachGop)
{
    const video::EncoderConfig config = PredictedConfig(1920, 1080, 3);

    struct Expected
    {
        StdVideoH265PictureType Type;
        int32_t Poc;
        int32_t Setup;
        int32_t Reference;
        int32_t Left;
    };

    // frames 0 to 6: IDR P P, IDR P P, IDR
    const Expected expected[]
    {
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_IDR, 0, 0, -1, 3 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_P, 1, 1, 0, 2 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_P, 2, 0, 1, 1 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_IDR, 0, 1, -1, 3 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_P, 1, 0, 1, 2 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_P, 2, 1, 0, 1 },
        Expected{ STD_VIDEO_H265_PICTURE_TYPE_IDR, 0, 0, -1, 3 },
    };

    for (int64_t frame = 0; frame < std::ssize(expected); ++frame)
    {
        const video::detail::FramePlan plan = video::detail::PlanFrame(config, frame);
        const Expected& want = expected[frame];
        EXPECT_EQ(plan.PictureType, want.Type) << "frame " << frame;
        EXPECT_EQ(plan.PicOrderCount, want.Poc) << "frame " << frame;
        EXPECT_EQ(plan.SetupSlot, want.Setup) << "frame " << frame;
        EXPECT_EQ(plan.ReferenceSlot, want.Reference) << "frame " << frame;
        EXPECT_EQ(plan.FramesLeftInGop, want.Left) << "frame " << frame;
    }

}

namespace
{
    video::detail::HevcCapabilities Rtx4080LikeCapabilities() noexcept
    {
        video::detail::HevcCapabilities capabilities{};
        capabilities.Video.flags = VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR;
        capabilities.Video.minBitstreamBufferOffsetAlignment = 256u;
        capabilities.Video.minBitstreamBufferSizeAlignment = 256u;
        capabilities.Video.minCodedExtent = VkExtent2D{ 129u, 129u };
        capabilities.Video.maxCodedExtent = VkExtent2D{ 8192u, 8192u };
        capabilities.Video.maxDpbSlots = 16u;
        capabilities.Video.maxActiveReferencePictures = 16u;

        capabilities.Encode.rateControlModes = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR | VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR |
                                               VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
        capabilities.Encode.maxRateControlLayers = 1u;
        capabilities.Encode.maxBitrate = 800'000'000u;
        capabilities.Encode.maxQualityLevels = 7u;
        capabilities.Encode.encodeInputPictureGranularity = VkExtent2D{ 1u, 1u };

        capabilities.H265.maxLevelIdc = STD_VIDEO_H265_LEVEL_IDC_6_2;
        capabilities.H265.ctbSizes = VK_VIDEO_ENCODE_H265_CTB_SIZE_32_BIT_KHR | VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR;
        capabilities.H265.transformBlockSizes = VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_4_BIT_KHR | VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_8_BIT_KHR |
                                                VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_16_BIT_KHR | VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_32_BIT_KHR;
        capabilities.H265.maxPPictureL0ReferenceCount = 4u;
        capabilities.H265.minQp = 0;
        capabilities.H265.maxQp = 51;
        capabilities.H265.stdSyntaxFlags = VK_VIDEO_ENCODE_H265_STD_SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET_BIT_KHR;
        return capabilities;
    }

    video::EncoderConfig IntraConfig(int32_t width, int32_t height) noexcept
    {
        return video::EncoderConfig
        {
            .Codec = video::VideoCodec::Hevc,
            .Width = width,
            .Height = height,
            .FrameRateNumerator = 60,
            .FrameRateDenominator = 1,
            .Gop = video::GopStructure::IntraOnly,
            .GopLength = 1,
            .Rate = video::RateControl::ConstantQp,
            .ConstantQp = 20,
            .AverageBitrateKbps = 0,
            .MaximumBitrateKbps = 0,
            .QualityLevel = 0,
            .Transfer = video::StreamTransfer::Srgb,
            .FramesInFlight = 3,
            .QueueIndex = 0,
        };
    }

    video::EncoderConfig PredictedConfig(int32_t width, int32_t height, int32_t gop_length) noexcept
    {
        video::EncoderConfig config = IntraConfig(width, height);
        config.Gop = video::GopStructure::IntraPredicted;
        config.GopLength = gop_length;
        config.AverageBitrateKbps = 20'000;
        config.MaximumBitrateKbps = 30'000;
        return config;
    }
}
