#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_CONFIG_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_CONFIG_HPP
#include <cstdint>

namespace video
{
    enum class VideoCodec : uint8_t
    {
        Invalid = 0,
        Hevc,
    };

    enum class GopStructure : uint8_t
    {
        Invalid = 0,
        /** @brief Every frame is an IDR frame. */
        IntraOnly,
        /** @brief An IDR frame, then GopLength - 1 P frames, each with the frame before it as its one reference. */
        IntraPredicted,
    };

    enum class RateControl : uint8_t
    {
        Invalid = 0,
        /** @brief Rate control is off: every slice has ConstantQp. */
        ConstantQp,
        /** @brief Variable bitrate around AverageBitrateKbps, capped at MaximumBitrateKbps. */
        VariableBitrate,
    };

    /** @brief The transfer characteristics that the stream's VUI states. The encoder does not change the R'G'B' values:
     *  this is only the tag that a player reads. */
    enum class StreamTransfer : uint8_t
    {
        Invalid = 0,
        /** @brief IEC 61966-2-1 (sRGB), transfer_characteristics 13. Correct for an sRGB-encoded source. */
        Srgb,
        /** @brief ITU-R BT.709, transfer_characteristics 1. */
        Bt709,
    };

    /** @brief Everything that an Encoder needs. No field has a default: each is a choice. */
    struct EncoderConfig
    {
        VideoCodec Codec;
        /** @brief The picture size in luma samples. Both must be even (4:2:0 chroma). */
        int32_t Width;
        int32_t Height;
        int32_t FrameRateNumerator;
        int32_t FrameRateDenominator;
        GopStructure Gop;
        /** @brief Frames from one IDR frame to the next. Must be 1 for IntraOnly. */
        int32_t GopLength;
        RateControl Rate;
        /** @brief The QP of every slice for ConstantQp. Not read for VariableBitrate. */
        int32_t ConstantQp;
        /** @brief Not read for ConstantQp. */
        int32_t AverageBitrateKbps;
        int32_t MaximumBitrateKbps;
        /** @brief The device's encode quality level, from 0 to its quality level count - 1. */
        int32_t QualityLevel;
        StreamTransfer Transfer;
        /** @brief The count of source images, bitstream buffers and command buffers: the frames that can be in flight. */
        int32_t FramesInFlight;
        /** @brief The index of the encode queue in the device's HEVC encode family. Two encoders on one queue must be
         *  driven from one thread. */
        int32_t QueueIndex;
    };
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_CONFIG_HPP
