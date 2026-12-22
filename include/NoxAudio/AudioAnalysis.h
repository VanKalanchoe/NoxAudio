#pragma once

// Measuring and finishing rendered sound: loudness (ITU-R BS.1770-4, the LUFS of EBU R 128), true peak, DC, a loop's seam, and a
// look-ahead limiter over a whole buffer. Samples are interleaved, 1 or 2 channels.

#include <cstdint>
#include <vector>

namespace NoxAudio
{
    struct AudioMeasurement
    {
        double Seconds = 0.0;
        float PeakDb = -120.0f;      // the loudest sample (dBFS)
        float TruePeakDb = -120.0f;  // between the samples too (4 times oversampled)
        float LoudnessLufs = -120.0f;       // integrated, gated: how loud music is
        float EffectLoudnessLufs = -120.0f; // the loudest 100 ms: how loud a short effect is (integrated needs 400 ms to mean anything)
        float RmsDb = -120.0f;
        float Dc = 0.0f;             // the mean of the worst channel (full scale 1)
        // Played as a loop: the jump from the last sample to the first beyond where the wave was heading, against the largest such
        // jump inside the sound itself. Up to 1 the seam is like any other place in it; well above 1 it clicks.
        float LoopSeam = 0.0f;
        float StartStep = 0.0f, EndStep = 0.0f; // the first and the last sample (full scale 1): what a one-shot jumps by at its ends
    };
    AudioMeasurement MeasureAudio(const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate);

    // The power in octave bands around 31.5, 63, 125 ... 16000 Hz (dBFS, 10 bands): what a sound is made of.
    std::vector<float> MeasureOctaveBands(const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate);

    // The gain (per frame, 0..1] that keeps every sample at or under the ceiling: it goes down over `lookAheadSeconds` before a peak
    // (never a step) and comes back over about `releaseSeconds`. `loop`: the end runs into the start.
    std::vector<float> LimiterGain(const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, float ceilingDb,
                                   bool loop, float lookAheadSeconds = 0.003f, float releaseSeconds = 0.08f);
    // The same, applied. Returns the largest reduction in dB (0 when nothing was too loud).
    float LimitPeaks(std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, float ceilingDb, bool loop);

    void ApplyGainDb(std::vector<float>& interleaved, float gainDb);
}
