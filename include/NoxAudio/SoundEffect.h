#pragma once

// Sound effects made in layers: oscillators, noise, grains, struck modes and recordings, each with its own pitch, envelope, filter
// and dirt, mixed, given a room and brought to one loudness. The same sound renders the same on every machine (Seed). Written by hand
// as text (.nsfx, YAML), made by MakeSoundEffect ("Coin", "Explosion" ...) and varied by MutateSoundEffect.
//
// A .nsfx file holds one sound, or a bank of them under Sounds:
//   Sounds:
//     Hit:
//       Layers:
//         - { Source: Sine, Frequency: 180, EndFrequency: 60, SlideTime: 0.08, Decay: 0.25 }
//         - { Source: Noise, Volume: -6, Decay: 0.08, Filter: LowPass, Cutoff: 4000, EndCutoff: 600 }
//     HeavyHit: { Like: Hit, Pitch: -5, Variants: 3 }        # a sound of the bank to start from; three files HeavyHit1 .. 3
//     Coin: { Preset: Coin, Seed: 7, Loudness: -20 }
//     Door:                                                   # recordings, by their path from the .nsfx file
//       Variants: 2                                           # the first variant takes the first file, the second the next one
//       Layers:
//         - { Source: Recording, File: [Recorded/slam_01.ogg, [Recorded/takes.wav, 4.42]], Speed: 0.8, Hold: 0.2, Decay: 0.4 }

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "NoxAudio/Music.h"

namespace NoxAudio
{
    inline constexpr const char* kSoundEffectExtension = ".nsfx";

    enum class SoundSource : uint8_t
    {
        Sine, Triangle, Saw, Square,
        Noise, PinkNoise, BrownNoise, // white, -3 dB and -6 dB an octave
        Metal,  // six squares at ratios no scale holds: cymbals, chains, blades
        Grains, // many short chirps at random times (Density, GrainTime ...): water, fire, rain, gravel, sparkle
        Modes,  // struck: a sine per entry of Modes, each dying at its own pace: wood, stone, glass, bells
        Recording // a sound file (Files), its loudest sample in the part that plays at 0 dB
    };
    enum class SoundFilter : uint8_t { None, LowPass, HighPass, BandPass };

    struct SoundMode
    {
        float Ratio = 1.0f;  // times Frequency
        float Db = 0.0f;
        float Decay = 0.3f;  // seconds to fall 60 dB
    };
    struct SoundFormant // a resonance of a throat or a box; the layer is the sum of its formants when it has any
    {
        float Frequency = 800.0f;
        float Q = 6.0f;
        float Db = 0.0f;
    };

    struct SoundFile
    {
        std::string Path;    // from the folder of the .nsfx file (SoundEffect::Folder), or a full one
        float From = 0.0f;   // seconds into it
    };

    // Times in seconds, frequencies in Hz. An End... value is reached SlideTime (CutoffTime) after the start, moving evenly in octaves.
    struct SoundLayer
    {
        SoundSource Source = SoundSource::Sine;
        float Volume = 0.0f;       // dB
        float Pan = 0.0f;          // -1 .. 1
        float Start = 0.0f;

        float Frequency = 440.0f;
        float EndFrequency = 0.0f; // 0: it stays
        float SlideTime = 0.0f;    // 0: over the layer's life
        float VibratoRate = 6.0f, VibratoDepth = 0.0f, VibratoDelay = 0.0f; // depth in semitones
        float JitterRate = 20.0f, JitterDepth = 0.0f; // the pitch wanders at random: throats, engines, wind
        std::vector<float> Arpeggio; // semitones, one after the other, ArpeggioTime each; the last stays
        float ArpeggioTime = 0.07f;
        bool ArpeggioHits = false;   // the envelope starts over with every step: a run of notes rather than one that jumps
        float FmRatio = 1.0f, FmIndex = 0.0f, FmDecay = 0.0f; // a sine that bends the phase; 0 decay: all along
        float Duty = 0.5f, EndDuty = 0.0f; // Square's pulse width
        int32_t Voices = 1;          // detuned copies, Detune cents apart from first to last
        float Detune = 15.0f;
        float Width = 0.5f;          // in a Stereo sound: how far noise, grains and voices spread

        float Attack = 0.002f, Hold = 0.0f, Decay = 0.2f; // Decay: seconds to fall 60 dB
        float Punch = 0.0f;          // louder at the start by this much (0.5: +50 %), gone when Hold ends
        bool Sustained = false;      // no decay: as long as the sound (Length, or a loop)
        int32_t Repeat = 1;          // hits, RepeatTime apart
        float RepeatTime = 0.1f, RepeatDb = 0.0f, RepeatPitch = 0.0f, RepeatJitter = 0.0f; // each louder / higher by; jitter 0..1 in time

        SoundFilter Filter = SoundFilter::None;
        float Cutoff = 2000.0f, EndCutoff = 0.0f, CutoffTime = 0.0f, Resonance = 0.1f; // resonance 0..1
        float LowCut = 0.0f, HighCut = 0.0f; // 0: none
        std::vector<SoundFormant> Formants;
        float Drive = 0.0f;          // 0 clean .. 1 warm .. 4 torn
        float Bits = 0.0f, CrushRate = 0.0f; // 0: as they are
        float TremoloRate = 8.0f, TremoloDepth = 0.0f;

        float Density = 60.0f;       // Grains: how many a second ...
        float GrainTime = 0.02f;     // ... how long each rings (60 dB)
        float GrainRise = 0.0f;      // ... semitones it goes up while it does (bubbles)
        float GrainSpread = 12.0f;   // ... semitones around Frequency they lie
        float GrainNoise = 0.0f;     // 0 sine .. 1 a burst of noise
        std::vector<SoundMode> Modes;

        std::vector<SoundFile> Files; // Recording: one of them plays, the next one in each variant ("File" in a .nsfx: a path, or a list)
        float Speed = 1.0f;           // ... this much faster and higher
    };

    struct SoundEffect
    {
        std::string Name;
        uint32_t Seed = 1;
        float Pitch = 0.0f;       // semitones, over everything with a frequency
        float Speed = 1.0f;       // 2: twice as fast (the pitch stays)
        bool Stereo = false;      // a sound with a place in the world is mono
        float Length = 0.0f;      // 0: until its layers have ended
        bool Loop = false;        // Length long and seamless: sustained layers blended over LoopBlend, the others' tails wrapped round
        float LoopBlend = 0.6f;
        float Loudness = -16.0f;  // LUFS of its loudest 100 ms
        float Ceiling = -1.0f;    // dBFS
        int32_t Variants = 1;     // how many files a bank renders of it, each a little different
        uint32_t Variant = 0;     // which of them this is (MutateSoundEffect sets it): picks the recording
        std::filesystem::path Folder; // where the paths of its recordings start (LoadSoundEffects: the file's folder)
        std::vector<SoundLayer> Layers;
        float ReverbDb = AudioDSP::kSilenceDb; // how much of it goes to a Reverb effect with these parameters
        std::vector<std::pair<std::string, float>> Reverb;
        std::vector<MusicEffect> Effects;      // over all of it
    };

    struct SoundEffectResult
    {
        std::vector<float> Interleaved;
        uint32_t Channels = 1;
        uint32_t Frames = 0;
        float LimitedDb = 0.0f;
    };
    bool RenderSoundEffect(const SoundEffect& effect, uint32_t sampleRate, SoundEffectResult& out, std::string& outError);

    // "Jump", "Coin" ...: a new sound of the kind for every seed.
    std::vector<std::string> SoundEffectPresetNames();
    bool MakeSoundEffect(const std::string& preset, uint32_t seed, SoundEffect& outEffect);
    // Every number a little different; amount 0.05 a variation, 0.3 another sound.
    SoundEffect MutateSoundEffect(const SoundEffect& effect, float amount, uint32_t seed);

    bool ParseSoundEffects(const std::string& text, std::vector<SoundEffect>& outEffects, std::string& outError);
    bool LoadSoundEffects(const std::filesystem::path& path, std::vector<SoundEffect>& outEffects, std::string& outError);
    std::string SoundEffectText(const std::vector<SoundEffect>& effects); // a bank; a sound alone reads the same
}
