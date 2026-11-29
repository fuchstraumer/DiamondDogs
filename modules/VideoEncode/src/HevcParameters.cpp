#include "HevcParameters.hpp"
#include "EncoderConfig.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace video::detail
{
    namespace
    {
        // ITU-T H.265 Table A.8, Main tier: MaxLumaPs and MaxLumaSr per level, in the order of StdVideoH265LevelIdc
        struct LevelLimits
        {
            StdVideoH265LevelIdc Level;
            int32_t LevelTimesTen;
            int64_t MaxLumaPictureSize;
            int64_t MaxLumaSampleRate;
        };

        constexpr std::array<LevelLimits, 13> k_Levels
        {
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_1_0, 10, 36'864, 552'960 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_2_0, 20, 122'880, 3'686'400 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_2_1, 21, 245'760, 7'372'800 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_3_0, 30, 552'960, 16'588'800 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_3_1, 31, 983'040, 33'177'600 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_4_0, 40, 2'228'224, 66'846'720 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_4_1, 41, 2'228'224, 133'693'440 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_5_0, 50, 8'912'896, 267'386'880 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_5_1, 51, 8'912'896, 534'773'760 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_5_2, 52, 8'912'896, 1'069'547'520 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_6_0, 60, 35'651'584, 1'069'547'520 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_6_1, 61, 35'651'584, 2'139'095'040 },
            LevelLimits{ STD_VIDEO_H265_LEVEL_IDC_6_2, 62, 35'651'584, 4'278'190'080 },
        };

        constexpr int32_t k_MinCodingBlockLog2 = 3;
        // the transform size limit of the Main profile: MaxTbLog2SizeY <= Min(CtbLog2SizeY, 5)
        constexpr int32_t k_MaxTransformLog2 = 5;
        // 8 bits of POC LSB. a P frame references the frame before it, so any LSB width works
        constexpr int32_t k_Log2MaxPicOrderCountLsbMinus4 = 4;
        constexpr int32_t k_MaxMergeCandidates = 5;
        constexpr int32_t k_ReferenceDpbSlots = 2;
        // an intra frame still reconstructs into a DPB slot: the RTX 4080 driver skips an encode with no setup slot,
        // silently (no validation message, no bitstream, no feedback)
        constexpr int32_t k_IntraDpbSlots = 1;

        // H.265 Table E.2 and E.3, and E.4
        constexpr uint8_t k_VideoFormatUnspecified = 5;
        constexpr uint8_t k_ColourPrimariesBt709 = 1;
        constexpr uint8_t k_TransferBt709 = 1;
        constexpr uint8_t k_TransferSrgb = 13;
        constexpr uint8_t k_MatrixBt709 = 1;
        // the 2x2 box filter of the conversion puts each chroma sample at the centre of its four luma samples
        constexpr uint8_t k_ChromaLocationCentre = 1;

        [[nodiscard]] EncodeError CheckConfig(const EncoderConfig& config) noexcept;
        [[nodiscard]] EncodeError CheckRateControl(const EncoderConfig& config, const HevcCapabilities& capabilities) noexcept;
        [[nodiscard]] int32_t AlignUp(int32_t value, int32_t alignment) noexcept;
        [[nodiscard]] int32_t LargestLog2Of(uint32_t mask, int32_t log2_of_bit_zero) noexcept;
        [[nodiscard]] int32_t SmallestLog2Of(uint32_t mask, int32_t log2_of_bit_zero) noexcept;
        [[nodiscard]] uint8_t TransferCharacteristicsOf(StreamTransfer transfer) noexcept;
        void FillVui(const EncoderConfig& config, StdVideoH265SequenceParameterSetVui& vui) noexcept;
        void FillSps(const HevcChoices& choices, const EncoderConfig& config, HevcParameterSets& sets) noexcept;
        void FillPps(const HevcChoices& choices, StdVideoH265PictureParameterSet& pps) noexcept;
    }

    EncodeResult<HevcChoices> ChooseHevcParameters(const EncoderConfig& config, const HevcCapabilities& capabilities) noexcept
    {
        if (const EncodeError configError = CheckConfig(config); configError != EncodeError::Success)
        {
            return std::unexpected(configError);
        }

        if (const EncodeError rateError = CheckRateControl(config, capabilities); rateError != EncodeError::Success)
        {
            return std::unexpected(rateError);
        }

        if (config.QualityLevel < 0 || config.QualityLevel >= static_cast<int32_t>(capabilities.Encode.maxQualityLevels))
        {
            return std::unexpected(EncodeError::QualityLevelOutOfRange);
        }

        HevcChoices choices{};
        choices.Log2CtbSize = LargestLog2Of(capabilities.H265.ctbSizes, 4);
        choices.Log2MinTransformSize = SmallestLog2Of(capabilities.H265.transformBlockSizes, 2);
        choices.Log2MaxTransformSize = std::min({ LargestLog2Of(capabilities.H265.transformBlockSizes, 2), choices.Log2CtbSize, k_MaxTransformLog2 });
        // the smallest transform must be smaller than the smallest coding block
        choices.Log2MinCodingBlockSize = std::max(k_MinCodingBlockLog2, choices.Log2MinTransformSize + 1);

        if (choices.Log2CtbSize < 0 || choices.Log2MinTransformSize < 0 || choices.Log2MinCodingBlockSize > choices.Log2CtbSize)
        {
            return std::unexpected(EncodeError::ProfileUnsupported);
        }

        // the picture size must be a multiple of the smallest coding block, and of the input granularity
        const int32_t minCodingBlock = 1 << choices.Log2MinCodingBlockSize;
        const int32_t alignWidth = std::max(minCodingBlock, static_cast<int32_t>(capabilities.Encode.encodeInputPictureGranularity.width));
        const int32_t alignHeight = std::max(minCodingBlock, static_cast<int32_t>(capabilities.Encode.encodeInputPictureGranularity.height));
        choices.CodedWidth = AlignUp(config.Width, alignWidth);
        choices.CodedHeight = AlignUp(config.Height, alignHeight);

        const VkExtent2D minExtent = capabilities.Video.minCodedExtent;
        const VkExtent2D maxExtent = capabilities.Video.maxCodedExtent;
        const bool extentFits = choices.CodedWidth >= static_cast<int32_t>(minExtent.width) &&
                                choices.CodedHeight >= static_cast<int32_t>(minExtent.height) &&
                                choices.CodedWidth <= static_cast<int32_t>(maxExtent.width) &&
                                choices.CodedHeight <= static_cast<int32_t>(maxExtent.height);

        if (!extentFits)
        {
            return std::unexpected(EncodeError::ExtentUnsupported);
        }

        choices.Level = ChooseLevel(choices.CodedWidth, choices.CodedHeight, config.FrameRateNumerator, config.FrameRateDenominator);

        if (choices.Level == STD_VIDEO_H265_LEVEL_IDC_INVALID || choices.Level > capabilities.H265.maxLevelIdc)
        {
            return std::unexpected(EncodeError::LevelUnsupported);
        }

        // the session needs at least one active reference whenever it has a DPB slot, though intra frames use none
        choices.DpbSlots = k_IntraDpbSlots;
        choices.ActiveReferences = 1;

        if (config.Gop == GopStructure::IntraPredicted)
        {
            const bool separateImages = (capabilities.Video.flags & VK_VIDEO_CAPABILITY_SEPARATE_REFERENCE_IMAGES_BIT_KHR) != 0u;
            const bool hasReferences = capabilities.Video.maxDpbSlots >= static_cast<uint32_t>(k_ReferenceDpbSlots) &&
                                       capabilities.Video.maxActiveReferencePictures >= 1u &&
                                       capabilities.H265.maxPPictureL0ReferenceCount >= 1u;

            if (!separateImages || !hasReferences)
            {
                return std::unexpected(EncodeError::ReferencesUnsupported);
            }

            choices.DpbSlots = k_ReferenceDpbSlots;
            choices.ActiveReferences = 1;
        }

        const VkVideoEncodeH265StdFlagsKHR syntax = capabilities.H265.stdSyntaxFlags;
        choices.SampleAdaptiveOffset = (syntax & VK_VIDEO_ENCODE_H265_STD_SAMPLE_ADAPTIVE_OFFSET_ENABLED_FLAG_SET_BIT_KHR) != 0u;
        choices.SignDataHiding = (syntax & VK_VIDEO_ENCODE_H265_STD_SIGN_DATA_HIDING_ENABLED_FLAG_SET_BIT_KHR) != 0u;
        // no capability bit covers cu_qp_delta_enabled_flag: leave it off, and the driver's PPS override turns it on
        // when its rate control needs it
        choices.CuQpDelta = false;
        choices.RateControlMode = config.Rate == RateControl::ConstantQp ? VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR
                                                                         : VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
        return choices;
    }

    StdVideoH265LevelIdc ChooseLevel(int32_t width, int32_t height, int32_t frame_rate_numerator, int32_t frame_rate_denominator) noexcept
    {
        const int64_t pictureSize = int64_t{ width } * int64_t{ height };
        // round the rate up, so that 29.97 frames per second counts against the limit like 30
        const int64_t sampleRate = (pictureSize * frame_rate_numerator + frame_rate_denominator - 1) / frame_rate_denominator;
        const int64_t largestSide = std::max(width, height);

        for (const LevelLimits& limits : k_Levels)
        {
            // each side is at most sqrt(MaxLumaPs * 8)
            const int64_t maxSideSquared = limits.MaxLumaPictureSize * 8;
            const bool fits = pictureSize <= limits.MaxLumaPictureSize && largestSide * largestSide <= maxSideSquared &&
                              sampleRate <= limits.MaxLumaSampleRate;

            if (fits)
            {
                return limits.Level;
            }

        }

        return STD_VIDEO_H265_LEVEL_IDC_INVALID;
    }

    int32_t LevelTimesTen(StdVideoH265LevelIdc level) noexcept
    {
        const auto matches = [level](const LevelLimits& limits) { return limits.Level == level; };
        const auto found = std::ranges::find_if(k_Levels, matches);
        return found == k_Levels.end() ? 0 : found->LevelTimesTen;
    }

    HevcParameterSets::HevcParameterSets(const EncoderConfig& config, const HevcChoices& choices) noexcept
    {
        ProfileTierLevel.flags.general_tier_flag = 0u;
        ProfileTierLevel.flags.general_progressive_source_flag = 1u;
        ProfileTierLevel.flags.general_frame_only_constraint_flag = 1u;
        ProfileTierLevel.general_profile_idc = STD_VIDEO_H265_PROFILE_IDC_MAIN;
        ProfileTierLevel.general_level_idc = choices.Level;

        // the DPB holds the reference and the current picture for IntraPredicted, the current picture for IntraOnly
        DecPicBufMgr.max_dec_pic_buffering_minus1[0] = static_cast<uint8_t>(std::max(choices.DpbSlots, 1) - 1);
        DecPicBufMgr.max_num_reorder_pics[0] = 0u;
        DecPicBufMgr.max_latency_increase_plus1[0] = 0u;

        FillVui(config, Vui);

        Vps.flags.vps_temporal_id_nesting_flag = 1u;
        Vps.flags.vps_sub_layer_ordering_info_present_flag = 1u;
        Vps.flags.vps_timing_info_present_flag = 1u;
        Vps.vps_video_parameter_set_id = 0u;
        Vps.vps_max_sub_layers_minus1 = 0u;
        Vps.vps_num_units_in_tick = static_cast<uint32_t>(config.FrameRateDenominator);
        Vps.vps_time_scale = static_cast<uint32_t>(config.FrameRateNumerator);
        Vps.pDecPicBufMgr = &DecPicBufMgr;
        Vps.pProfileTierLevel = &ProfileTierLevel;

        FillSps(choices, config, *this);
        FillPps(choices, Pps);
    }

    FramePlan PlanFrame(const EncoderConfig& config, int64_t frame_index) noexcept
    {
        FramePlan plan{};

        if (config.Gop == GopStructure::IntraOnly)
        {
            plan.PictureType = STD_VIDEO_H265_PICTURE_TYPE_IDR;
            plan.SetupSlot = 0;
            plan.FramesLeftInGop = 1;
            return plan;
        }

        const int64_t positionInGop = frame_index % config.GopLength;
        plan.PicOrderCount = static_cast<int32_t>(positionInGop);
        plan.SetupSlot = static_cast<int32_t>(frame_index % k_ReferenceDpbSlots);
        plan.FramesLeftInGop = config.GopLength - static_cast<int32_t>(positionInGop);

        if (positionInGop == 0)
        {
            plan.PictureType = STD_VIDEO_H265_PICTURE_TYPE_IDR;
            return plan;
        }

        plan.PictureType = STD_VIDEO_H265_PICTURE_TYPE_P;
        plan.ReferenceSlot = static_cast<int32_t>((frame_index - 1) % k_ReferenceDpbSlots);
        plan.ReferencePicOrderCount = plan.PicOrderCount - 1;
        return plan;
    }

    namespace
    {
        EncodeError CheckConfig(const EncoderConfig& config) noexcept
        {
            const bool sizeValid = config.Width > 0 && config.Height > 0 && config.Width % 2 == 0 && config.Height % 2 == 0;
            const bool rateValid = config.FrameRateNumerator > 0 && config.FrameRateDenominator > 0;
            const bool gopValid = (config.Gop == GopStructure::IntraOnly && config.GopLength == 1) ||
                                  (config.Gop == GopStructure::IntraPredicted && config.GopLength >= 1);
            const bool enumsValid = config.Codec == VideoCodec::Hevc && config.Rate != RateControl::Invalid &&
                                    config.Transfer != StreamTransfer::Invalid;
            const bool ringValid = config.FramesInFlight >= 1 && config.QueueIndex >= 0;

            return (sizeValid && rateValid && gopValid && enumsValid && ringValid) ? EncodeError::Success : EncodeError::InvalidConfig;
        }

        EncodeError CheckRateControl(const EncoderConfig& config, const HevcCapabilities& capabilities) noexcept
        {
            const VkVideoEncodeRateControlModeFlagsKHR modes = capabilities.Encode.rateControlModes;

            if (config.Rate == RateControl::ConstantQp)
            {
                if ((modes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) == 0u)
                {
                    return EncodeError::RateControlUnsupported;
                }

                const bool qpInRange = config.ConstantQp >= capabilities.H265.minQp && config.ConstantQp <= capabilities.H265.maxQp;
                return qpInRange ? EncodeError::Success : EncodeError::QpOutOfRange;
            }

            if ((modes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR) == 0u || capabilities.Encode.maxRateControlLayers < 1u)
            {
                return EncodeError::RateControlUnsupported;
            }

            const bool bitratesValid = config.AverageBitrateKbps > 0 && config.MaximumBitrateKbps >= config.AverageBitrateKbps &&
                                       static_cast<uint64_t>(config.MaximumBitrateKbps) * 1000u <= capabilities.Encode.maxBitrate;
            return bitratesValid ? EncodeError::Success : EncodeError::InvalidConfig;
        }

        int32_t AlignUp(int32_t value, int32_t alignment) noexcept
        {
            return (value + alignment - 1) / alignment * alignment;
        }

        // the CTB and transform size masks set bit n for size 2^(log2_of_bit_zero + n)
        int32_t LargestLog2Of(uint32_t mask, int32_t log2_of_bit_zero) noexcept
        {
            if (mask == 0u)
            {
                return -1;
            }

            return log2_of_bit_zero + 31 - std::countl_zero(mask);
        }

        int32_t SmallestLog2Of(uint32_t mask, int32_t log2_of_bit_zero) noexcept
        {
            if (mask == 0u)
            {
                return -1;
            }

            return log2_of_bit_zero + std::countr_zero(mask);
        }

        uint8_t TransferCharacteristicsOf(StreamTransfer transfer) noexcept
        {
            switch (transfer)
            {
            case StreamTransfer::Srgb:
                return k_TransferSrgb;
            case StreamTransfer::Bt709:
                return k_TransferBt709;
            default:
                return k_TransferBt709;
            }
        }

        void FillVui(const EncoderConfig& config, StdVideoH265SequenceParameterSetVui& vui) noexcept
        {
            vui.flags.video_signal_type_present_flag = 1u;
            vui.flags.video_full_range_flag = 0u;
            vui.flags.colour_description_present_flag = 1u;
            vui.flags.chroma_loc_info_present_flag = 1u;
            vui.flags.vui_timing_info_present_flag = 1u;
            vui.video_format = k_VideoFormatUnspecified;
            vui.colour_primaries = k_ColourPrimariesBt709;
            vui.transfer_characteristics = TransferCharacteristicsOf(config.Transfer);
            vui.matrix_coeffs = k_MatrixBt709;
            vui.chroma_sample_loc_type_top_field = k_ChromaLocationCentre;
            vui.chroma_sample_loc_type_bottom_field = k_ChromaLocationCentre;
            vui.vui_num_units_in_tick = static_cast<uint32_t>(config.FrameRateDenominator);
            vui.vui_time_scale = static_cast<uint32_t>(config.FrameRateNumerator);
        }

        void FillSps(const HevcChoices& choices, const EncoderConfig& config, HevcParameterSets& sets) noexcept
        {
            StdVideoH265SequenceParameterSet& sps = sets.Sps;
            const bool cropped = choices.CodedWidth != config.Width || choices.CodedHeight != config.Height;

            sps.flags.sps_temporal_id_nesting_flag = 1u;
            sps.flags.conformance_window_flag = cropped ? 1u : 0u;
            sps.flags.sps_sub_layer_ordering_info_present_flag = 1u;
            sps.flags.amp_enabled_flag = 1u;
            sps.flags.sample_adaptive_offset_enabled_flag = choices.SampleAdaptiveOffset ? 1u : 0u;
            sps.flags.strong_intra_smoothing_enabled_flag = 1u;
            sps.flags.vui_parameters_present_flag = 1u;
            sps.chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420;
            sps.pic_width_in_luma_samples = static_cast<uint32_t>(choices.CodedWidth);
            sps.pic_height_in_luma_samples = static_cast<uint32_t>(choices.CodedHeight);
            sps.sps_video_parameter_set_id = 0u;
            sps.sps_max_sub_layers_minus1 = 0u;
            sps.sps_seq_parameter_set_id = 0u;
            sps.bit_depth_luma_minus8 = 0u;
            sps.bit_depth_chroma_minus8 = 0u;
            sps.log2_max_pic_order_cnt_lsb_minus4 = static_cast<uint8_t>(k_Log2MaxPicOrderCountLsbMinus4);
            sps.log2_min_luma_coding_block_size_minus3 = static_cast<uint8_t>(choices.Log2MinCodingBlockSize - 3);
            sps.log2_diff_max_min_luma_coding_block_size = static_cast<uint8_t>(choices.Log2CtbSize - choices.Log2MinCodingBlockSize);
            sps.log2_min_luma_transform_block_size_minus2 = static_cast<uint8_t>(choices.Log2MinTransformSize - 2);
            sps.log2_diff_max_min_luma_transform_block_size = static_cast<uint8_t>(choices.Log2MaxTransformSize - choices.Log2MinTransformSize);
            // the deepest split from a CTB to the smallest transform
            const uint8_t hierarchyDepth = static_cast<uint8_t>(choices.Log2CtbSize - choices.Log2MinTransformSize);
            sps.max_transform_hierarchy_depth_inter = hierarchyDepth;
            sps.max_transform_hierarchy_depth_intra = hierarchyDepth;
            sps.num_short_term_ref_pic_sets = 0u;
            sps.num_long_term_ref_pics_sps = 0u;

            // the window offsets count chroma samples: SubWidthC and SubHeightC are 2 for 4:2:0
            sps.conf_win_right_offset = static_cast<uint32_t>((choices.CodedWidth - config.Width) / 2);
            sps.conf_win_bottom_offset = static_cast<uint32_t>((choices.CodedHeight - config.Height) / 2);

            sps.pProfileTierLevel = &sets.ProfileTierLevel;
            sps.pDecPicBufMgr = &sets.DecPicBufMgr;
            sps.pSequenceParameterSetVui = &sets.Vui;
        }

        void FillPps(const HevcChoices& choices, StdVideoH265PictureParameterSet& pps) noexcept
        {
            pps.flags.sign_data_hiding_enabled_flag = choices.SignDataHiding ? 1u : 0u;
            pps.flags.cu_qp_delta_enabled_flag = choices.CuQpDelta ? 1u : 0u;
            pps.flags.pps_loop_filter_across_slices_enabled_flag = 1u;
            pps.pps_pic_parameter_set_id = 0u;
            pps.pps_seq_parameter_set_id = 0u;
            pps.sps_video_parameter_set_id = 0u;
            pps.num_ref_idx_l0_default_active_minus1 = 0u;
            pps.num_ref_idx_l1_default_active_minus1 = 0u;
            pps.init_qp_minus26 = 0;
            pps.diff_cu_qp_delta_depth = 0u;
        }
    }
}
