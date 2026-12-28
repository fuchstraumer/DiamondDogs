#include "AudioSettings.hpp"
#include <cmath>

namespace audio
{

float LinearGain(const AudioSettings& settings) noexcept
{
    if (!settings.Enabled)
    {
        return 0.0f;
    }

    return std::pow(10.0f, settings.VolumeDb / 20.0f);
}

}
