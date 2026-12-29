#include "SoundClip.hpp"
#include "io/MappedFile.hpp"
#include <cstddef>
#include <expected>
#include <span>
#include <utility>

namespace audio
{

namespace
{
    [[nodiscard]] ClipLoadResult Failure(AudioResult code, ma_result backend);
    [[nodiscard]] ClipLoadResult ReadAllFrames(ma_decoder& decoder, ClipFormat format);
}

ClipLoadResult LoadSoundClip(const std::filesystem::path& path,
                             ClipFormat format,
                             const ma_allocation_callbacks& allocation)
{
    using foundation::io::MappedFile;

    const std::expected<MappedFile, foundation::io::MappedFileResult> file =
        MappedFile::Open(path, MappedFile::OpenOptions{ .Ordering = MappedFile::AccessOrdering::Sequential });

    if (!file.has_value())
    {
        return Failure(AudioResult::FileUnreadable, MA_SUCCESS);
    }

    const std::span<const std::byte> bytes = file->ReadBytes();
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32,
                                                      static_cast<ma_uint32>(format.ChannelCount),
                                                      static_cast<ma_uint32>(format.SampleRate));
    config.allocationCallbacks = allocation;
    config.resampling.linear.lpfOrder = MA_MAX_FILTER_ORDER;

    ma_decoder decoder;
    const ma_result opened = ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &decoder);

    if (opened != MA_SUCCESS)
    {
        return Failure(AudioResult::DecodeFailed, opened);
    }

    ClipLoadResult loaded = ReadAllFrames(decoder, format);
    ma_decoder_uninit(&decoder);
    return loaded;
}

namespace
{
    ClipLoadResult Failure(AudioResult code, ma_result backend)
    {
        return ClipLoadResult{ .Code = code, .Backend = backend, .Clip = {} };
    }

    ClipLoadResult ReadAllFrames(ma_decoder& decoder, ClipFormat format)
    {
        const size_t channelCount = static_cast<size_t>(format.ChannelCount);
        const size_t growthFrames = static_cast<size_t>(format.SampleRate);

        // some formats do not know their length, and a resampled length can be a frame off, so this is only a hint
        ma_uint64 expectedFrames = 0u;
        (void)ma_decoder_get_length_in_pcm_frames(&decoder, &expectedFrames);

        std::vector<float> samples;
        samples.resize((static_cast<size_t>(expectedFrames) + growthFrames) * channelCount);
        size_t frameCount = 0u;
        ma_result result = MA_SUCCESS;

        while (result == MA_SUCCESS)
        {
            const size_t capacityFrames = samples.size() / channelCount;

            if (frameCount == capacityFrames)
            {
                samples.resize((capacityFrames + growthFrames) * channelCount);
                continue;
            }

            ma_uint64 framesRead = 0u;
            result = ma_decoder_read_pcm_frames(&decoder,
                                                samples.data() + (frameCount * channelCount),
                                                capacityFrames - frameCount,
                                                &framesRead);
            frameCount += static_cast<size_t>(framesRead);
        }

        if (result != MA_AT_END || frameCount == 0u)
        {
            return Failure(AudioResult::DecodeFailed, result);
        }

        samples.resize(frameCount * channelCount);
        samples.shrink_to_fit();

        return ClipLoadResult
        {
            .Code = AudioResult::Success,
            .Backend = MA_SUCCESS,
            .Clip = SoundClip
            {
                .Samples = std::move(samples),
                .ChannelCount = format.ChannelCount,
                .FrameCount = static_cast<int64_t>(frameCount),
            },
        };
    }
}

}
