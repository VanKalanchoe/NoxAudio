#pragma once

// Shared by the offline renderers (Music.cpp, SoundEffect.cpp).

#include <string>
#include <utility>
#include <vector>

#include "NoxAudio/AudioEffects.h"

namespace NoxAudio
{
    // An effect over a whole stereo buffer. A loop goes through more than once and the last time is kept, so its start already rings
    // with its end; an LFO is tuned to come round a whole number of times, or it would jump at the seam. `send`: only the wet sound.
    bool RunEffect(std::vector<float>& audio, AudioEffectType type, const std::vector<std::pair<std::string, float>>& parameters, double beatSeconds,
                   float rate, bool loop, bool send, std::string& outError);
}
