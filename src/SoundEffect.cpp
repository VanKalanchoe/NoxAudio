#include "NoxAudio/SoundEffect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <sstream>
#include <stdexcept>

#include <yaml-cpp/yaml.h>

#include "AudioNodeHelpers.h"
#include "MixInternal.h"
#include "NoxAudio/AudioAnalysis.h"
#include "NoxAudio/AudioClip.h"
#include "NoxAudio/AudioEffects.h"

namespace NoxAudio
{
    namespace
    {
        using namespace NodeHelpers;

        constexpr uint32_t kOversample = 2;
        constexpr float kNepers60 = 6.9078f; // ln(1000): a fall of 60 dB

        // The numbers of a layer by name: read, written and mutated from one table.
        enum class Vary : uint8_t { Ratio, Decibels, Unit, No }; // how a mutation moves it
        struct LayerField { const char* Name; float SoundLayer::* Member; Vary How; float Min, Max; };
        constexpr LayerField kLayerFields[] = {
            { "Volume", &SoundLayer::Volume, Vary::Decibels, -80, 24 }, { "Pan", &SoundLayer::Pan, Vary::No, -1, 1 }, { "Start", &SoundLayer::Start, Vary::Ratio, 0, 60 },
            { "Frequency", &SoundLayer::Frequency, Vary::Ratio, 1, 24000 }, { "EndFrequency", &SoundLayer::EndFrequency, Vary::Ratio, 0, 24000 },
            { "SlideTime", &SoundLayer::SlideTime, Vary::Ratio, 0, 60 }, { "VibratoRate", &SoundLayer::VibratoRate, Vary::Ratio, 0, 200 },
            { "VibratoDepth", &SoundLayer::VibratoDepth, Vary::Ratio, 0, 48 }, { "VibratoDelay", &SoundLayer::VibratoDelay, Vary::Ratio, 0, 60 },
            { "JitterRate", &SoundLayer::JitterRate, Vary::Ratio, 0, 2000 }, { "JitterDepth", &SoundLayer::JitterDepth, Vary::Ratio, 0, 48 },
            { "ArpeggioTime", &SoundLayer::ArpeggioTime, Vary::Ratio, 0.001f, 60 }, { "FmRatio", &SoundLayer::FmRatio, Vary::Ratio, 0, 64 },
            { "FmIndex", &SoundLayer::FmIndex, Vary::Ratio, 0, 100 }, { "FmDecay", &SoundLayer::FmDecay, Vary::Ratio, 0, 60 },
            { "Duty", &SoundLayer::Duty, Vary::Unit, 0.02f, 0.98f }, { "EndDuty", &SoundLayer::EndDuty, Vary::Unit, 0, 0.98f },
            { "Detune", &SoundLayer::Detune, Vary::Ratio, 0, 2400 }, { "Width", &SoundLayer::Width, Vary::No, 0, 1 },
            { "Attack", &SoundLayer::Attack, Vary::Ratio, 0, 60 }, { "Hold", &SoundLayer::Hold, Vary::Ratio, 0, 60 }, { "Decay", &SoundLayer::Decay, Vary::Ratio, 0, 60 },
            { "Punch", &SoundLayer::Punch, Vary::Ratio, 0, 10 }, { "RepeatTime", &SoundLayer::RepeatTime, Vary::Ratio, 0.001f, 60 },
            { "RepeatDb", &SoundLayer::RepeatDb, Vary::No, -80, 24 }, { "RepeatPitch", &SoundLayer::RepeatPitch, Vary::No, -48, 48 },
            { "RepeatJitter", &SoundLayer::RepeatJitter, Vary::No, 0, 1 }, { "Cutoff", &SoundLayer::Cutoff, Vary::Ratio, 10, 24000 },
            { "EndCutoff", &SoundLayer::EndCutoff, Vary::Ratio, 0, 24000 }, { "CutoffTime", &SoundLayer::CutoffTime, Vary::Ratio, 0, 60 },
            { "Resonance", &SoundLayer::Resonance, Vary::Unit, 0, 1 }, { "LowCut", &SoundLayer::LowCut, Vary::Ratio, 0, 24000 },
            { "HighCut", &SoundLayer::HighCut, Vary::Ratio, 0, 24000 }, { "Drive", &SoundLayer::Drive, Vary::Ratio, 0, 20 }, { "Bits", &SoundLayer::Bits, Vary::No, 0, 24 },
            { "CrushRate", &SoundLayer::CrushRate, Vary::Ratio, 0, 48000 }, { "TremoloRate", &SoundLayer::TremoloRate, Vary::Ratio, 0, 2000 },
            { "TremoloDepth", &SoundLayer::TremoloDepth, Vary::Unit, 0, 1 }, { "Density", &SoundLayer::Density, Vary::Ratio, 0, 5000 },
            { "GrainTime", &SoundLayer::GrainTime, Vary::Ratio, 0.0005f, 10 }, { "GrainRise", &SoundLayer::GrainRise, Vary::Ratio, -60, 60 },
            { "GrainSpread", &SoundLayer::GrainSpread, Vary::Ratio, 0, 96 }, { "GrainNoise", &SoundLayer::GrainNoise, Vary::Unit, 0, 1 },
            { "Speed", &SoundLayer::Speed, Vary::Ratio, 0.05f, 20 },
        };
        struct IntField { const char* Name; int32_t SoundLayer::* Member; int32_t Min, Max; };
        constexpr IntField kLayerInts[] = { { "Voices", &SoundLayer::Voices, 1, 16 }, { "Repeat", &SoundLayer::Repeat, 1, 200 } };
        struct BoolField { const char* Name; bool SoundLayer::* Member; };
        constexpr BoolField kLayerBools[] = { { "ArpeggioHits", &SoundLayer::ArpeggioHits }, { "Sustained", &SoundLayer::Sustained } };
        struct EffectField { const char* Name; float SoundEffect::* Member; float Min, Max; };
        constexpr EffectField kEffectFields[] = {
            { "Pitch", &SoundEffect::Pitch, -60, 60 }, { "Speed", &SoundEffect::Speed, 0.05f, 20 }, { "Length", &SoundEffect::Length, 0, 600 },
            { "LoopBlend", &SoundEffect::LoopBlend, 0, 30 }, { "Loudness", &SoundEffect::Loudness, -70, 0 }, { "Ceiling", &SoundEffect::Ceiling, -40, 0 }
        };
        constexpr const char* kSources[] = { "Sine", "Triangle", "Saw", "Square", "Noise", "PinkNoise", "BrownNoise", "Metal", "Grains", "Modes", "Recording" };
        constexpr const char* kFilters[] = { "None", "LowPass", "HighPass", "BandPass" };

        float Wrap(float phase) { return phase - std::floor(phase); }

        // A value that goes from `from` to `to` in `time`, evenly in octaves; `to` 0: it stays.
        float Slide(float from, float to, float time, float t)
        {
            if (to <= 0.0f || from <= 0.0f)
                return from;
            return from * std::pow(to / from, time > 0.0f ? std::min(t / time, 1.0f) : 1.0f);
        }

        struct NoiseSource
        {
            Random Rng;
            float B[7] = {}, Brown = 0.0f;
            float Tick(SoundSource type)
            {
                const float white = Rng.Bipolar();
                if (type == SoundSource::PinkNoise) // Paul Kellet's filter, as the Noise node
                {
                    B[0] = 0.99886f * B[0] + white * 0.0555179f;
                    B[1] = 0.99332f * B[1] + white * 0.0750759f;
                    B[2] = 0.96900f * B[2] + white * 0.1538520f;
                    B[3] = 0.86650f * B[3] + white * 0.3104856f;
                    B[4] = 0.55000f * B[4] + white * 0.5329522f;
                    B[5] = -0.7616f * B[5] - white * 0.0168980f;
                    const float pink = B[0] + B[1] + B[2] + B[3] + B[4] + B[5] + B[6] + white * 0.5362f;
                    B[6] = white * 0.115926f;
                    return pink * 0.16f;
                }
                if (type == SoundSource::BrownNoise)
                {
                    Brown = (Brown + 0.02f * white) / 1.02f;
                    return Brown * 5.0f;
                }
                return white * 0.7f;
            }
        };

        // Simper's state variable filter.
        struct Filter2
        {
            float S1 = 0.0f, S2 = 0.0f, A1 = 1, A2 = 0, A3 = 0, K = 2;
            void Set(float frequency, float k, float rate)
            {
                const float g = std::tan(kPi * std::clamp(frequency, 10.0f, rate * 0.45f) / rate);
                K = k;
                A1 = 1.0f / (1.0f + g * (g + K));
                A2 = g * A1;
                A3 = g * A2;
            }
            float Tick(float in, SoundFilter type)
            {
                const float v3 = in - S2, v1 = A1 * S1 + A2 * v3, v2 = S2 + A2 * S1 + A3 * v3;
                S1 = 2.0f * v1 - S1;
                S2 = 2.0f * v2 - S2;
                return type == SoundFilter::LowPass ? v2 : type == SoundFilter::HighPass ? in - K * v1 - v2 : v1 * K;
            }
        };

        float LayerHitSeconds(const SoundLayer& layer)
        {
            const float body = layer.Attack + layer.Hold + layer.Decay;
            return layer.Arpeggio.empty() ? body : std::max(body, layer.ArpeggioTime * static_cast<float>(layer.Arpeggio.size() - 1) + (layer.ArpeggioHits ? body : 0.0f));
        }
        float LayerSeconds(const SoundLayer& layer)
        {
            return layer.Start + LayerHitSeconds(layer) + layer.RepeatTime * static_cast<float>(layer.Repeat - 1) * (1.0f + 0.5f * layer.RepeatJitter);
        }

        // The loudness envelope at `t` seconds after a hit (or an arpeggio step that hits).
        float EnvelopeAt(const SoundLayer& layer, float t)
        {
            if (t < 0.0f)
                return 0.0f;
            const float attack = std::max(layer.Attack, 0.0005f); // (half a millisecond at least: no click)
            float value = t < attack ? t / attack : 1.0f;
            const float after = t - attack - layer.Hold;
            if (!layer.Sustained && after > 0.0f)
                value *= layer.Decay > 0.0f && after < layer.Decay * 1.2f ? std::exp(-kNepers60 * after / layer.Decay) : 0.0f;
            if (layer.Punch > 0.0f)
                value *= 1.0f + layer.Punch * std::clamp(1.0f - (t - attack) / std::max(layer.Hold + 0.25f * layer.Decay, 0.01f), 0.0f, 1.0f);
            return value;
        }

        // The recording a layer plays: stereo at its own rate, from where it starts.
        struct Take
        {
            std::vector<float> Samples; // two a frame
            float Rate = 48000.0f;
            size_t Frames() const { return Samples.size() / 2; }
            // Between its samples by Catmull-Rom (a recording has little near its Nyquist).
            float At(double frame, size_t channel) const
            {
                const auto i = static_cast<ptrdiff_t>(frame);
                const float t = static_cast<float>(frame - static_cast<double>(i));
                auto get = [&](ptrdiff_t at) { return at >= 0 && at < static_cast<ptrdiff_t>(Frames()) ? Samples[static_cast<size_t>(at) * 2 + channel] : 0.0f; };
                const float a = get(i - 1), b = get(i), c = get(i + 1), d = get(i + 2);
                return b + 0.5f * t * (c - a + t * (2.0f * a - 5.0f * b + 4.0f * c - d + t * (3.0f * (b - c) + d - a)));
            }
        };
        bool LoadTake(const SoundEffect& effect, const SoundLayer& layer, float pitch, Take& out, std::string& outError)
        {
            const SoundFile& file = layer.Files[effect.Variant % layer.Files.size()];
            // (without its ../..: Windows opens at most 260 letters)
            const std::filesystem::path path = std::filesystem::absolute(effect.Folder / std::filesystem::path(std::u8string(file.Path.begin(), file.Path.end()))).lexically_normal();
            const Ref<AudioClip> clip = AudioClip::Load(path, AudioLoadType::DecompressOnLoad);
            if (!clip || clip->GetSamples().empty() || clip->GetChannels() < 1)
            {
                outError = "The recording " + file.Path + " cannot be read.";
                return false;
            }
            const std::vector<float>& in = clip->GetSamples();
            const size_t channels = clip->GetChannels(), frames = in.size() / channels;
            out.Rate = static_cast<float>(clip->GetSampleRate());
            const size_t from = static_cast<size_t>(file.From * out.Rate);
            if (from >= frames)
            {
                outError = "The recording " + file.Path + " ends before second " + std::to_string(file.From) + ".";
                return false;
            }
            const size_t count = layer.Sustained ? frames - from : std::min(frames - from, static_cast<size_t>((LayerHitSeconds(layer) * 1.05f + 0.01f) * out.Rate * layer.Speed * pitch) + 4);
            out.Samples.resize(count * 2);
            float peak = 0.0f;
            for (size_t i = 0; i < count; ++i)
                for (size_t c = 0; c < 2; ++c)
                {
                    const float value = in[(from + i) * channels + std::min(c, channels - 1)];
                    out.Samples[i * 2 + c] = value;
                    peak = std::max(peak, std::fabs(value));
                }
            if (peak < 1e-5f)
            {
                outError = "The recording " + file.Path + " is silent there.";
                return false;
            }
            for (float& sample : out.Samples)
                sample /= peak;
            return true;
        }

        // One hit of a layer into `out` (stereo at `rate`), from frame `first`.
        void RenderHit(const SoundLayer& layer, const Take& take, float pitch, float gain, float width, uint32_t seed, float rate, size_t first, std::vector<float>& out)
        {
            const size_t total = out.size() / 2;
            if (first >= total)
                return;
            const float hit = layer.Sustained ? static_cast<float>(total) / rate : LayerHitSeconds(layer) * 1.05f + 0.002f;
            const size_t frames = std::min(total - first, static_cast<size_t>(hit * rate));
            const float life = layer.Sustained ? hit : layer.Attack + layer.Hold + 0.5f * layer.Decay;
            const float slideTime = layer.SlideTime > 0.0f ? layer.SlideTime : life;
            const float cutoffTime = layer.CutoffTime > 0.0f ? layer.CutoffTime : life;
            const float base = layer.Frequency * pitch;
            Random rng;
            rng.Seed(seed);
            NoiseSource noise[3];
            for (NoiseSource& source : noise)
                source.Rng.Seed(rng.Next());
            const bool noisy = layer.Source == SoundSource::Noise || layer.Source == SoundSource::PinkNoise || layer.Source == SoundSource::BrownNoise;

            struct Voice { float Phase = 0, Fm = 0, Ratio = 1, Left = 1, Right = 1; };
            std::vector<Voice> voices(static_cast<size_t>(std::max(layer.Voices, 1)));
            for (size_t v = 0; v < voices.size(); ++v)
            {
                const float place = voices.size() > 1 ? 2.0f * static_cast<float>(v) / static_cast<float>(voices.size() - 1) - 1.0f : 0.0f;
                voices[v].Ratio = std::exp2(place * layer.Detune * 0.5f / 1200.0f);
                voices[v].Phase = voices.size() > 1 ? rng.Unit() : 0.0f;
                const float each = 1.0f / std::sqrt(static_cast<float>(voices.size()));
                const float pan = place * (v % 2 ? -1.0f : 1.0f) * width;
                voices[v].Left = each * std::sqrt(1.0f - pan);
                voices[v].Right = each * std::sqrt(1.0f + pan);
            }
            std::array<float, 6> metal;
            for (float& phase : metal)
                phase = rng.Unit();
            std::vector<float> modePhase(layer.Modes.size(), 0.0f);

            struct Grain { size_t At; float Frequency, Gain, Left, Right, Phase; uint32_t Random; };
            std::vector<Grain> grains, sounding;
            if (layer.Source == SoundSource::Grains && layer.Density > 0.0f)
            {
                double t = 0.0;
                while (true)
                {
                    t += -std::log(std::max(rng.Unit(), 1e-6f)) / layer.Density;
                    if (t * rate >= static_cast<double>(frames))
                        break;
                    const float pan = rng.Bipolar() * width;
                    grains.push_back({ static_cast<size_t>(t * rate), std::exp2(rng.Bipolar() * layer.GrainSpread / 12.0f), 0.25f + 0.75f * rng.Unit(),
                                       std::sqrt(1.0f - pan), std::sqrt(1.0f + pan), 0.0f, rng.Next() | 1u });
                }
            }
            size_t nextGrain = 0;
            double takeAt = 0.0;
            const float grainFall = std::exp(-kNepers60 / std::max(layer.GrainTime * rate, 1.0f));
            const float grainRise = std::exp2(layer.GrainRise / 12.0f / std::max(layer.GrainTime * rate, 1.0f));

            Filter2 filter[2], lowCut[2], highCut[2];
            std::vector<std::array<Filter2, 2>> formants(layer.Formants.size());
            for (size_t f = 0; f < formants.size(); ++f)
                for (Filter2& one : formants[f])
                    one.Set(layer.Formants[f].Frequency * pitch, 1.0f / std::max(layer.Formants[f].Q, 0.3f), rate);
            for (int c = 0; c < 2; ++c)
            {
                lowCut[c].Set(layer.LowCut * pitch, 1.414f, rate);
                highCut[c].Set(layer.HighCut * pitch, 1.414f, rate);
            }
            const float panLeft = std::sqrt(1.0f - std::clamp(layer.Pan, -1.0f, 1.0f)), panRight = std::sqrt(1.0f + std::clamp(layer.Pan, -1.0f, 1.0f));
            const float driveGain = 1.0f + 3.0f * layer.Drive, driveBack = layer.Drive > 0.0f ? 1.0f / std::tanh(std::min(driveGain, 4.0f)) : 1.0f;
            float jitterFrom = 0.0f, jitterTo = rng.Bipolar(), jitterAt = 0.0f, crushPhase = 1.0f, crushed[2] = {};
            const float k = 2.0f - 1.94f * std::clamp(layer.Resonance, 0.0f, 1.0f);

            for (size_t i = 0; i < frames; ++i)
            {
                const float t = static_cast<float>(i) / rate;
                float semitones = 0.0f, stepTime = t;
                if (!layer.Arpeggio.empty())
                {
                    const size_t step = std::min(static_cast<size_t>(t / layer.ArpeggioTime), layer.Arpeggio.size() - 1);
                    semitones += layer.Arpeggio[step];
                    if (layer.ArpeggioHits)
                        stepTime = t - static_cast<float>(step) * layer.ArpeggioTime;
                }
                if (layer.VibratoDepth > 0.0f && t > layer.VibratoDelay)
                    semitones += layer.VibratoDepth * std::sin(kTwoPi * layer.VibratoRate * (t - layer.VibratoDelay));
                if (layer.JitterDepth > 0.0f)
                {
                    jitterAt += layer.JitterRate / rate;
                    if (jitterAt >= 1.0f)
                    {
                        jitterAt -= 1.0f;
                        jitterFrom = jitterTo;
                        jitterTo = rng.Bipolar();
                    }
                    semitones += layer.JitterDepth * (jitterFrom + (jitterTo - jitterFrom) * jitterAt * jitterAt * (3.0f - 2.0f * jitterAt));
                }
                const float frequency = Slide(base, layer.EndFrequency * pitch, slideTime, t) * (semitones != 0.0f ? std::exp2(semitones / 12.0f) : 1.0f);
                float envelope = EnvelopeAt(layer, stepTime);
                // (an arpeggio step that starts over: the one before it goes out within its last 1.5 ms, or it clicks)
                if (layer.ArpeggioHits && stepTime > layer.ArpeggioTime - 0.0015f && t < layer.ArpeggioTime * static_cast<float>(layer.Arpeggio.size() - 1))
                    envelope *= std::max((layer.ArpeggioTime - stepTime) / 0.0015f, 0.0f);
                const float bend = layer.FmIndex > 0.0f ? layer.FmIndex * (layer.FmDecay > 0.0f ? std::exp(-kNepers60 * stepTime / layer.FmDecay) : 1.0f) : 0.0f;

                float l = 0.0f, r = 0.0f;
                if (noisy)
                {
                    const float common = noise[0].Tick(layer.Source);
                    if (width > 0.0f)
                    {
                        const float together = std::sqrt(1.0f - width), apart = std::sqrt(width);
                        l = common * together + noise[1].Tick(layer.Source) * apart;
                        r = common * together + noise[2].Tick(layer.Source) * apart;
                    }
                    else
                        l = r = common;
                }
                else if (layer.Source == SoundSource::Recording)
                {
                    l = take.At(takeAt, 0);
                    r = take.At(takeAt, 1);
                    const float middle = 0.5f * (l + r);
                    l = middle + (l - middle) * width;
                    r = middle + (r - middle) * width;
                    takeAt += static_cast<double>(layer.Speed * pitch * (semitones != 0.0f ? std::exp2(semitones / 12.0f) : 1.0f) * take.Rate / rate);
                }
                else if (layer.Source == SoundSource::Metal)
                {
                    constexpr float kRatios[6] = { 1.0f, 1.342f, 1.2312f, 1.6532f, 1.9523f, 2.1523f };
                    float sums[2] = {};
                    for (int m = 0; m < 6; ++m)
                    {
                        const float dt = std::min(frequency * kRatios[m] / rate, 0.4f);
                        const float p = metal[m];
                        sums[m % 2] += (p < 0.5f ? 1.0f : -1.0f) + PolyBlep(p, dt) - PolyBlep(Wrap(p + 0.5f), dt);
                        metal[m] = Wrap(p + dt);
                    }
                    const float middle = (sums[0] + sums[1]) * 0.5f;
                    l = 0.28f * (middle + (sums[0] - middle) * width);
                    r = 0.28f * (middle + (sums[1] - middle) * width);
                }
                else if (layer.Source == SoundSource::Modes)
                {
                    for (size_t m = 0; m < layer.Modes.size(); ++m)
                    {
                        const SoundMode& mode = layer.Modes[m];
                        const float dt = frequency * mode.Ratio / rate;
                        if (dt > 0.45f)
                            continue;
                        const float value = std::sin(kTwoPi * modePhase[m]) * AudioDSP::DbToLinear(mode.Db) * std::exp(-kNepers60 * stepTime / std::max(mode.Decay, 0.001f));
                        modePhase[m] = Wrap(modePhase[m] + dt);
                        const float pan = (m % 2 ? -0.5f : 0.5f) * (m ? width : 0.0f);
                        l += value * (1.0f - pan);
                        r += value * (1.0f + pan);
                    }
                }
                else if (layer.Source == SoundSource::Grains)
                {
                    for (; nextGrain < grains.size() && grains[nextGrain].At <= i; ++nextGrain)
                        sounding.push_back(grains[nextGrain]);
                    for (size_t g = 0; g < sounding.size();)
                    {
                        Grain& grain = sounding[g];
                        const float age = static_cast<float>(i - grain.At) / rate;
                        grain.Random ^= grain.Random << 13;
                        grain.Random ^= grain.Random >> 17;
                        grain.Random ^= grain.Random << 5;
                        const float white = static_cast<float>(grain.Random >> 8) / 8388608.0f - 1.0f;
                        const float value = (std::sin(kTwoPi * grain.Phase) * (1.0f - layer.GrainNoise) + white * layer.GrainNoise) * grain.Gain * std::min(age / 0.0004f, 1.0f);
                        l += value * grain.Left;
                        r += value * grain.Right;
                        grain.Phase = Wrap(grain.Phase + std::min(frequency * grain.Frequency / rate, 0.45f));
                        grain.Frequency *= grainRise;
                        grain.Gain *= grainFall;
                        if (grain.Gain < 0.0005f)
                        {
                            sounding[g] = sounding.back();
                            sounding.pop_back();
                        }
                        else
                            ++g;
                    }
                }
                else
                {
                    const float width01 = Slide(layer.Duty, layer.EndDuty, slideTime, t);
                    for (Voice& voice : voices)
                    {
                        const float dt = std::min(frequency * voice.Ratio / rate, 0.45f);
                        float p = voice.Phase;
                        if (bend > 0.0f)
                        {
                            p = Wrap(p + bend * std::sin(kTwoPi * voice.Fm) / kTwoPi);
                            voice.Fm = Wrap(voice.Fm + std::min(dt * layer.FmRatio, 0.49f));
                        }
                        float value;
                        switch (layer.Source)
                        {
                        case SoundSource::Triangle:
                        {
                            const float q = Wrap(p + 0.75f); // (from zero, going up)
                            value = 4.0f * std::fabs(q - 0.5f) - 1.0f + 8.0f * dt * (PolyBlamp(Wrap(q + 0.5f), dt) - PolyBlamp(q, dt));
                            break;
                        }
                        case SoundSource::Saw:
                        {
                            const float q = Wrap(p + 0.5f);
                            value = (2.0f * q - 1.0f - PolyBlep(q, dt)) * 0.8f;
                            break;
                        }
                        case SoundSource::Square:
                            value = ((p < width01 ? 1.0f : -1.0f) + PolyBlep(p, dt) - PolyBlep(Wrap(p + 1.0f - width01), dt) - (2.0f * width01 - 1.0f)) * 0.7f;
                            break;
                        default:
                            value = std::sin(kTwoPi * p);
                            break;
                        }
                        voice.Phase = Wrap(voice.Phase + dt);
                        l += value * voice.Left;
                        r += value * voice.Right;
                    }
                }

                if (!layer.Formants.empty())
                {
                    float sumL = 0.0f, sumR = 0.0f;
                    for (size_t f = 0; f < formants.size(); ++f)
                    {
                        const float level = AudioDSP::DbToLinear(layer.Formants[f].Db) * 1.6f;
                        sumL += formants[f][0].Tick(l, SoundFilter::BandPass) * level;
                        sumR += formants[f][1].Tick(r, SoundFilter::BandPass) * level;
                    }
                    l = sumL;
                    r = sumR;
                }
                if (layer.Drive > 0.0f)
                {
                    l = std::tanh(l * driveGain) * driveBack;
                    r = std::tanh(r * driveGain) * driveBack;
                }
                if (layer.Filter != SoundFilter::None)
                {
                    if (i % 8 == 0)
                        for (Filter2& one : filter)
                            one.Set(Slide(layer.Cutoff, layer.EndCutoff, cutoffTime, t) * pitch, k, rate);
                    l = filter[0].Tick(l, layer.Filter);
                    r = filter[1].Tick(r, layer.Filter);
                }
                if (layer.CrushRate > 0.0f || layer.Bits > 0.0f)
                {
                    crushPhase += layer.CrushRate > 0.0f ? layer.CrushRate / rate : 1.0f;
                    if (crushPhase >= 1.0f)
                    {
                        crushPhase -= std::floor(crushPhase);
                        const float steps = layer.Bits > 0.0f ? std::exp2(layer.Bits - 1.0f) : 0.0f;
                        crushed[0] = steps > 0.0f ? std::round(l * steps) / steps : l;
                        crushed[1] = steps > 0.0f ? std::round(r * steps) / steps : r;
                    }
                    l = crushed[0];
                    r = crushed[1];
                }
                if (layer.LowCut > 0.0f)
                {
                    l = lowCut[0].Tick(l, SoundFilter::HighPass);
                    r = lowCut[1].Tick(r, SoundFilter::HighPass);
                }
                if (layer.HighCut > 0.0f)
                {
                    l = highCut[0].Tick(l, SoundFilter::LowPass);
                    r = highCut[1].Tick(r, SoundFilter::LowPass);
                }
                if (layer.TremoloDepth > 0.0f)
                    envelope *= 1.0f - layer.TremoloDepth * (0.5f - 0.5f * std::cos(kTwoPi * layer.TremoloRate * t));
                // Whatever ends this hit (its decay's cut, the sound's end), its last 2 ms go down to nothing.
                const float end = layer.Sustained ? 1.0f : std::min(static_cast<float>(frames - i) / (0.002f * rate), 1.0f);
                out[(first + i) * 2] += l * envelope * gain * panLeft * end;
                out[(first + i) * 2 + 1] += r * envelope * gain * panRight * end;
            }
        }

        // Down to the output rate: a linear-phase half-band low pass (127 taps, flat to 20 kHz at 48 kHz).
        std::vector<float> HalveRate(const std::vector<float>& in)
        {
            constexpr int kHalf = 63;
            static const std::array<float, 2 * kHalf + 1> taps = []
            {
                std::array<float, 2 * kHalf + 1> t{};
                double sum = 0.0;
                for (int n = -kHalf; n <= kHalf; ++n)
                {
                    const double x = n * 0.5 * 0.955; // (the corner a little under the new Nyquist)
                    const double sinc = n == 0 ? 1.0 : std::sin(3.14159265358979 * x) / (3.14159265358979 * x);
                    const double w = 0.42 + 0.5 * std::cos(3.14159265358979 * n / (kHalf + 1)) + 0.08 * std::cos(2.0 * 3.14159265358979 * n / (kHalf + 1));
                    t[static_cast<size_t>(n + kHalf)] = static_cast<float>(sinc * w);
                    sum += sinc * w;
                }
                for (float& tap : t)
                    tap = static_cast<float>(tap / sum);
                return t;
            }();
            const ptrdiff_t frames = static_cast<ptrdiff_t>(in.size() / 2);
            std::vector<float> out(static_cast<size_t>(frames / 2) * 2, 0.0f);
            for (ptrdiff_t i = 0; i < frames / 2; ++i)
                for (int n = -kHalf; n <= kHalf; ++n)
                {
                    const ptrdiff_t at = i * 2 + n;
                    if (at < 0 || at >= frames)
                        continue;
                    const float tap = taps[static_cast<size_t>(n + kHalf)];
                    out[static_cast<size_t>(i) * 2] += in[static_cast<size_t>(at) * 2] * tap;
                    out[static_cast<size_t>(i) * 2 + 1] += in[static_cast<size_t>(at) * 2 + 1] * tap;
                }
            return out;
        }
    }

    bool RenderSoundEffect(const SoundEffect& effect, uint32_t sampleRate, SoundEffectResult& out, std::string& outError)
    {
        out = {};
        if (effect.Layers.empty() || sampleRate < 8000)
        {
            outError = effect.Layers.empty() ? "A sound needs at least one layer." : "The sample rate is 8000 Hz or more.";
            return false;
        }
        if (effect.Loop && !(effect.Length > 0.0f))
        {
            outError = "A looping sound has a Length.";
            return false;
        }
        SoundEffect sound = effect;
        const float speed = 1.0f / std::max(effect.Speed, 0.05f), pitch = std::exp2(effect.Pitch / 12.0f);
        float seconds = 0.0f;
        for (SoundLayer& layer : sound.Layers)
        {
            for (float SoundLayer::* time : { &SoundLayer::Start, &SoundLayer::SlideTime, &SoundLayer::VibratoDelay, &SoundLayer::ArpeggioTime, &SoundLayer::FmDecay, &SoundLayer::Attack,
                                              &SoundLayer::Hold, &SoundLayer::Decay, &SoundLayer::RepeatTime, &SoundLayer::CutoffTime })
                layer.*time *= speed;
            for (SoundMode& mode : layer.Modes)
                mode.Decay *= speed;
            layer.ArpeggioTime = std::max(layer.ArpeggioTime, 0.001f);
            layer.Repeat = std::clamp(layer.Repeat, 1, 1000);
            seconds = std::max(seconds, LayerSeconds(layer));
        }
        const float length = effect.Length > 0.0f ? effect.Length * speed : seconds;
        if (!(length > 0.0f) || length > 600.0f)
        {
            outError = "A sound is between 0 and 600 seconds long.";
            return false;
        }
        const float rate = static_cast<float>(sampleRate) * kOversample;
        const size_t frames = std::max<size_t>(static_cast<size_t>(std::llround(length * static_cast<float>(sampleRate))), 1); // (at the output rate)
        const size_t blend = effect.Loop ? std::min(static_cast<size_t>(effect.LoopBlend * static_cast<float>(sampleRate)), frames / 2) : 0;

        std::vector<float> mix(frames * 2, 0.0f);
        for (size_t index = 0; index < sound.Layers.size(); ++index)
        {
            const SoundLayer& layer = sound.Layers[index];
            const float width = effect.Stereo ? std::clamp(layer.Width, 0.0f, 1.0f) : 0.0f;
            const size_t own = effect.Loop ? (layer.Sustained ? frames + blend : std::max(frames, static_cast<size_t>((LayerSeconds(layer) * 1.06f + 0.01f) * static_cast<float>(sampleRate)))) : frames;
            std::vector<float> high(own * kOversample * 2, 0.0f);
            Random rng;
            rng.Seed((effect.Seed * 7919u + static_cast<uint32_t>(index) * 104729u + 13u) * 2654435761u);
            rng.Next();
            Take take;
            if (layer.Source == SoundSource::Recording && layer.Files.empty())
            {
                outError = "The source Recording needs its File.";
                return false;
            }
            if (layer.Source == SoundSource::Recording && !LoadTake(effect, layer, pitch * std::exp2(std::max(layer.RepeatPitch, 0.0f) * static_cast<float>(layer.Repeat - 1) / 12.0f), take, outError))
                return false;
            for (int32_t hit = 0; hit < layer.Repeat; ++hit)
            {
                const float jitter = hit > 0 ? layer.RepeatJitter * 0.5f * rng.Bipolar() : 0.0f;
                const float at = layer.Start + layer.RepeatTime * (static_cast<float>(hit) + jitter);
                RenderHit(layer, take, pitch * std::exp2(layer.RepeatPitch * static_cast<float>(hit) / 12.0f),
                          AudioDSP::DbToGain(layer.Volume) * AudioDSP::DbToLinear(layer.RepeatDb * static_cast<float>(hit)), width, rng.Next(), rate,
                          static_cast<size_t>(std::max(at, 0.0f) * rate), high);
            }
            const std::vector<float> low = HalveRate(high);
            if (effect.Loop && layer.Sustained && blend > 0)
            {
                // What comes after the end fades out over the start fading in: the start is then what follows the end.
                for (size_t i = 0; i < frames; ++i)
                    for (size_t c = 0; c < 2; ++c)
                    {
                        const float x = i < blend ? (static_cast<float>(i) + 0.5f) / static_cast<float>(blend) : 1.0f;
                        const float in = i < blend ? std::sin(x * kPi * 0.5f) : 1.0f, tail = i < blend ? std::cos(x * kPi * 0.5f) : 0.0f;
                        mix[i * 2 + c] += low[i * 2 + c] * in + (i < blend ? low[(frames + i) * 2 + c] * tail : 0.0f);
                    }
            }
            else
                for (size_t i = 0; i < low.size(); ++i)
                    mix[i % mix.size()] += low[i];
        }

        for (const MusicEffect& item : effect.Effects)
            if (!RunEffect(mix, item.Type, item.Parameters, 0.5, static_cast<float>(sampleRate), effect.Loop, false, outError))
                return false;
        if (effect.ReverbDb > AudioDSP::kSilenceDb)
        {
            float tail = 1.8f;
            for (const auto& [name, value] : effect.Reverb)
                if (name == "Decay Time")
                    tail = value;
            if (!effect.Loop)
                mix.resize(mix.size() + static_cast<size_t>((tail + 0.2f) * static_cast<float>(sampleRate)) * 2, 0.0f);
            std::vector<float> wet = mix;
            ApplyGainDb(wet, effect.ReverbDb);
            if (!RunEffect(wet, AudioEffectType::Reverb, effect.Reverb, 0.5, static_cast<float>(sampleRate), effect.Loop, true, outError))
                return false;
            for (size_t i = 0; i < mix.size(); ++i)
                mix[i] += wet[i];
        }

        std::vector<float> samples;
        out.Channels = effect.Stereo ? 2 : 1;
        if (effect.Stereo)
            samples = std::move(mix);
        else
            for (size_t i = 0; i < mix.size() / 2; ++i)
                samples.push_back(0.5f * (mix[i * 2] + mix[i * 2 + 1]));

        // No DC: a loop loses its mean, a one-shot goes through a 15 Hz high pass (its mean over a decay would be a step at both ends).
        for (uint32_t c = 0; c < out.Channels; ++c)
        {
            if (effect.Loop)
            {
                double mean = 0.0;
                for (size_t i = c; i < samples.size(); i += out.Channels)
                    mean += samples[i];
                mean /= static_cast<double>(samples.size() / out.Channels);
                for (size_t i = c; i < samples.size(); i += out.Channels)
                    samples[i] -= static_cast<float>(mean);
            }
            else
            {
                AudioDSP::Biquad high;
                high.Set(AudioDSP::BiquadType::HighPass, 15.0f, 0.707f, 0.0f, static_cast<float>(sampleRate));
                for (size_t i = c; i < samples.size(); i += out.Channels)
                    samples[i] = high.Process(samples[i]);
            }
        }

        // The loudness it is meant to have: up to 6 dB of its peaks go to the limiter for it, not more (a click stays a click).
        const AudioMeasurement measured = MeasureAudio(samples, out.Channels, sampleRate);
        if (measured.PeakDb <= -119.0f)
        {
            outError = "The sound is silent.";
            return false;
        }
        const float gain = std::min(effect.Loudness - measured.EffectLoudnessLufs, effect.Ceiling + 6.0f - measured.PeakDb);
        ApplyGainDb(samples, gain);
        out.LimitedDb = LimitPeaks(samples, out.Channels, sampleRate, effect.Ceiling, effect.Loop);

        if (!effect.Loop)
        {
            // The silent end goes (under -66 dB of full scale), what is left ends in a short fade.
            size_t end = samples.size() / out.Channels;
            auto quiet = [&](size_t frame)
            {
                for (uint32_t c = 0; c < out.Channels; ++c)
                    if (std::fabs(samples[frame * out.Channels + c]) > 0.0005f)
                        return false;
                return true;
            };
            while (end > 1 && quiet(end - 1))
                --end;
            end = std::min(end + sampleRate / 100, samples.size() / out.Channels);
            samples.resize(end * out.Channels);
            const size_t fade = std::min<size_t>(end, sampleRate / 100);
            for (size_t i = 0; i < fade; ++i)
                for (uint32_t c = 0; c < out.Channels; ++c)
                    samples[(end - 1 - i) * out.Channels + c] *= static_cast<float>(i) / static_cast<float>(fade);
        }
        out.Frames = static_cast<uint32_t>(samples.size() / out.Channels);
        out.Interleaved = std::move(samples);
        return true;
    }

    // ---- Presets and mutation -------------------------------------------------------------------------------------------------

    namespace
    {
        struct Dice
        {
            Random Rng;
            explicit Dice(uint32_t seed) { Rng.Seed((seed + 1u) * 2654435761u); Rng.Next(); Rng.Next(); }
            float operator()(float from, float to) { return from + (to - from) * Rng.Unit(); }
            float Octaves(float from, float to) { return from * std::pow(to / from, Rng.Unit()); } // evenly in pitch
            bool Chance(float p) { return Rng.Unit() < p; }
        };
        SoundLayer Tone(SoundSource source, float frequency, float decay, float volume = 0.0f)
        {
            SoundLayer layer;
            layer.Source = source;
            layer.Frequency = frequency;
            layer.Decay = decay;
            layer.Volume = volume;
            return layer;
        }
        SoundLayer Hiss(SoundSource source, SoundFilter filter, float cutoff, float endCutoff, float decay, float volume = 0.0f)
        {
            SoundLayer layer = Tone(source, 440.0f, decay, volume);
            layer.Filter = filter;
            layer.Cutoff = cutoff;
            layer.EndCutoff = endCutoff;
            return layer;
        }

        using Maker = void (*)(Dice&, SoundEffect&);
        const std::vector<std::pair<const char*, Maker>>& Presets()
        {
            static const std::vector<std::pair<const char*, Maker>> presets = {
                { "Jump", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(d.Chance(0.5f) ? SoundSource::Square : SoundSource::Triangle, d.Octaves(180, 360), d(0.22f, 0.4f));
                    tone.EndFrequency = tone.Frequency * d(1.7f, 2.6f);
                    tone.SlideTime = d(0.1f, 0.2f);
                    tone.Hold = 0.04f;
                    tone.Duty = d(0.25f, 0.5f);
                    tone.HighCut = 5000;
                    e.Layers = { tone, Hiss(SoundSource::Noise, SoundFilter::BandPass, 900, 2400, 0.12f, -18) };
                } },
                { "Coin", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(d.Chance(0.5f) ? SoundSource::Square : SoundSource::Sine, d.Octaves(800, 1300), d(0.5f, 0.8f));
                    tone.Arpeggio = { 0, d.Chance(0.5f) ? 5.0f : 7.0f };
                    tone.ArpeggioTime = d(0.05f, 0.08f);
                    tone.Punch = 0.4f;
                    tone.HighCut = 9000;
                    SoundLayer shine = Tone(SoundSource::Sine, tone.Frequency * 3.0f, 0.35f, -14);
                    shine.Arpeggio = tone.Arpeggio;
                    shine.ArpeggioTime = tone.ArpeggioTime;
                    e.Layers = { tone, shine };
                    e.Loudness = -19;
                } },
                { "PowerUp", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(SoundSource::Square, d.Octaves(260, 440), 0.35f);
                    tone.Arpeggio = d.Chance(0.5f) ? std::vector<float>{ 0, 4, 7, 12, 16, 19, 24 } : std::vector<float>{ 0, 5, 7, 12, 17, 19, 24 };
                    tone.ArpeggioTime = d(0.045f, 0.075f);
                    tone.ArpeggioHits = true;
                    tone.Duty = d(0.2f, 0.5f);
                    tone.HighCut = 7000;
                    SoundLayer bell = tone;
                    bell.Source = SoundSource::Sine;
                    bell.Frequency *= 2;
                    bell.Volume = -8;
                    e.Layers = { tone, bell };
                    e.ReverbDb = -14;
                    e.Reverb = { { "Decay Time", 0.9f } };
                } },
                { "Laser", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(d.Chance(0.5f) ? SoundSource::Saw : SoundSource::Square, d.Octaves(1200, 3200), d(0.18f, 0.35f));
                    tone.EndFrequency = d.Octaves(110, 300);
                    tone.SlideTime = d(0.1f, 0.22f);
                    tone.Voices = 2;
                    tone.Detune = d(10, 40);
                    tone.HighCut = 8000;
                    e.Layers = { tone, Hiss(SoundSource::Noise, SoundFilter::HighPass, 2500, 0, 0.05f, -10) };
                } },
                { "Shot", [](Dice& d, SoundEffect& e) {
                    SoundLayer thump = Tone(SoundSource::Sine, d(130, 200), d(0.14f, 0.24f));
                    thump.EndFrequency = d(42, 60);
                    thump.SlideTime = 0.05f;
                    thump.Drive = 1;
                    SoundLayer crack = Hiss(SoundSource::Noise, SoundFilter::LowPass, d(7000, 12000), d(600, 1400), d(0.16f, 0.3f), 2);
                    crack.CutoffTime = 0.08f;
                    crack.Drive = 1.5f;
                    crack.Punch = 1;
                    e.Layers = { thump, crack, Hiss(SoundSource::Noise, SoundFilter::HighPass, 4000, 0, 0.015f, 0) };
                    e.ReverbDb = -16;
                    e.Reverb = { { "Decay Time", d(0.4f, 0.8f) } };
                } },
                { "Explosion", [](Dice& d, SoundEffect& e) {
                    SoundLayer boom = Tone(SoundSource::Sine, d(90, 140), d(0.7f, 1.2f));
                    boom.EndFrequency = d(26, 38);
                    boom.SlideTime = d(0.2f, 0.4f);
                    boom.Drive = 1.6f;
                    SoundLayer body = Hiss(SoundSource::BrownNoise, SoundFilter::LowPass, d(3500, 6500), d(120, 260), d(1.1f, 2.0f), 4);
                    body.Drive = 1.2f;
                    body.Hold = 0.06f;
                    SoundLayer debris;
                    debris.Source = SoundSource::Grains;
                    debris.Frequency = d(500, 1100);
                    debris.Density = 90;
                    debris.GrainTime = 0.03f;
                    debris.GrainNoise = 0.8f;
                    debris.GrainSpread = 20;
                    debris.Start = 0.08f;
                    debris.Decay = 1.4f;
                    debris.Volume = -10;
                    e.Layers = { boom, body, Hiss(SoundSource::Noise, SoundFilter::LowPass, 12000, 2000, 0.12f, 0), debris };
                    e.ReverbDb = -12;
                    e.Reverb = { { "Decay Time", d(1.0f, 1.8f) } };
                    e.Loudness = -13;
                } },
                { "Hit", [](Dice& d, SoundEffect& e) {
                    SoundLayer thud = Tone(SoundSource::Sine, d(160, 260), d(0.12f, 0.2f));
                    thud.EndFrequency = d(55, 90);
                    thud.SlideTime = 0.06f;
                    thud.Drive = 0.6f;
                    e.Layers = { thud, Hiss(SoundSource::Noise, SoundFilter::LowPass, d(3000, 6000), d(500, 900), d(0.07f, 0.13f), -3) };
                } },
                { "Hurt", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(SoundSource::Saw, d(300, 480), d(0.2f, 0.32f));
                    tone.EndFrequency = tone.Frequency * d(0.35f, 0.55f);
                    tone.Drive = 1;
                    tone.HighCut = 4500;
                    e.Layers = { tone, Hiss(SoundSource::Noise, SoundFilter::BandPass, 1800, 700, 0.12f, -4) };
                } },
                { "Click", [](Dice& d, SoundEffect& e) {
                    e.Layers = { Tone(SoundSource::Sine, d.Octaves(1100, 2000), d(0.03f, 0.05f)), Hiss(SoundSource::Noise, SoundFilter::BandPass, 3500, 0, 0.008f, -8) };
                    e.Loudness = -26;
                } },
                { "Hover", [](Dice& d, SoundEffect& e) {
                    e.Layers = { Tone(SoundSource::Sine, d.Octaves(1500, 2400), 0.035f) };
                    e.Loudness = -32;
                } },
                { "Confirm", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(SoundSource::Triangle, d.Octaves(520, 720), 0.28f);
                    tone.Arpeggio = { 0, d.Chance(0.5f) ? 7.0f : 5.0f };
                    tone.ArpeggioTime = 0.07f;
                    tone.ArpeggioHits = true;
                    e.Layers = { tone };
                    e.Loudness = -22;
                } },
                { "Cancel", [](Dice& d, SoundEffect& e) {
                    SoundLayer tone = Tone(SoundSource::Triangle, d.Octaves(480, 620), 0.24f);
                    tone.Arpeggio = { 0, d.Chance(0.5f) ? -5.0f : -7.0f };
                    tone.ArpeggioTime = 0.07f;
                    tone.ArpeggioHits = true;
                    e.Layers = { tone };
                    e.Loudness = -23;
                } },
                { "Footstep", [](Dice& d, SoundEffect& e) {
                    SoundLayer heel = Hiss(SoundSource::PinkNoise, SoundFilter::LowPass, d(700, 1500), d(200, 400), d(0.06f, 0.1f));
                    SoundLayer scuff = Hiss(SoundSource::Noise, SoundFilter::BandPass, d(1800, 3500), 0, d(0.05f, 0.09f), -10);
                    scuff.Start = d(0.02f, 0.04f);
                    scuff.Attack = 0.01f;
                    e.Layers = { heel, scuff, Tone(SoundSource::Sine, d(80, 120), 0.07f, -3) };
                    e.Loudness = -26;
                } },
                { "Water", [](Dice& d, SoundEffect& e) {
                    SoundLayer drops;
                    drops.Source = SoundSource::Grains;
                    drops.Frequency = d(700, 1200);
                    drops.Density = d(70, 140);
                    drops.GrainTime = 0.05f;
                    drops.GrainRise = 7;
                    drops.GrainSpread = 14;
                    drops.Attack = 0.05f;
                    drops.Hold = 0.25f;
                    drops.Decay = 0.5f;
                    SoundLayer wash = Hiss(SoundSource::Noise, SoundFilter::BandPass, d(1200, 2200), 0, 0.5f, -10);
                    wash.Attack = 0.06f;
                    wash.Hold = 0.2f;
                    e.Layers = { drops, wash };
                    e.Loudness = -21;
                } },
                { "Dig", [](Dice& d, SoundEffect& e) {
                    SoundLayer blade = Hiss(SoundSource::Noise, SoundFilter::BandPass, d(1500, 2600), d(600, 900), d(0.1f, 0.16f));
                    blade.Attack = 0.012f;
                    SoundLayer crumbs;
                    crumbs.Source = SoundSource::Grains;
                    crumbs.Frequency = d(700, 1300);
                    crumbs.Density = 160;
                    crumbs.GrainTime = 0.012f;
                    crumbs.GrainNoise = 0.7f;
                    crumbs.Start = 0.05f;
                    crumbs.Decay = 0.3f;
                    crumbs.Volume = -5;
                    e.Layers = { blade, crumbs, Tone(SoundSource::Sine, d(90, 130), 0.1f, -2) };
                    e.Loudness = -20;
                } },
                { "Chop", [](Dice& d, SoundEffect& e) {
                    SoundLayer wood;
                    wood.Source = SoundSource::Modes;
                    wood.Frequency = d(280, 420);
                    wood.Modes = { { 1, 0, 0.12f }, { 2.42f, -5, 0.07f }, { 4.1f, -9, 0.04f }, { 6.3f, -13, 0.03f } };
                    wood.Decay = 0.3f;
                    e.Layers = { wood, Hiss(SoundSource::Noise, SoundFilter::LowPass, 6000, 900, 0.05f, -2), Tone(SoundSource::Sine, d(100, 140), 0.1f, -4) };
                    e.Loudness = -18;
                } },
                { "Door", [](Dice& d, SoundEffect& e) {
                    SoundLayer creak = Tone(SoundSource::Saw, d(60, 90), 0.1f, -14);
                    creak.EndFrequency = d(110, 170);
                    creak.Hold = 0.3f;
                    creak.Attack = 0.05f;
                    creak.JitterDepth = 3;
                    creak.Formants = { { 700, 8, 0 }, { 1500, 9, -4 }, { 2600, 9, -8 } };
                    SoundLayer latch;
                    latch.Source = SoundSource::Modes;
                    latch.Frequency = d(170, 230);
                    latch.Modes = { { 1, 0, 0.14f }, { 2.7f, -6, 0.07f }, { 5.1f, -12, 0.03f } };
                    latch.Start = 0.42f;
                    latch.Decay = 0.3f;
                    SoundLayer thump = Hiss(SoundSource::Noise, SoundFilter::LowPass, 2500, 300, 0.09f, -4);
                    thump.Start = 0.42f;
                    e.Layers = { creak, latch, thump };
                    e.Loudness = -20;
                } },
                { "Whoosh", [](Dice& d, SoundEffect& e) {
                    SoundLayer air = Hiss(SoundSource::Noise, SoundFilter::BandPass, d(500, 900), d(1800, 3200), 0.16f);
                    air.Attack = d(0.06f, 0.1f);
                    air.Resonance = 0.35f;
                    e.Layers = { air };
                    e.Loudness = -22;
                } },
                { "Growl", [](Dice& d, SoundEffect& e) {
                    SoundLayer throat = Tone(SoundSource::Saw, d(55, 95), d(0.4f, 0.7f));
                    throat.EndFrequency = throat.Frequency * d(0.6f, 0.85f);
                    throat.Attack = 0.05f;
                    throat.Hold = d(0.15f, 0.4f);
                    throat.JitterDepth = 1.5f;
                    throat.JitterRate = 35;
                    throat.TremoloRate = d(22, 34);
                    throat.TremoloDepth = 0.6f;
                    throat.FmRatio = 0.5f;
                    throat.FmIndex = 1.5f;
                    throat.Formants = { { d(350, 550), 4, 0 }, { d(900, 1300), 5, -5 }, { d(2200, 2800), 6, -13 } };
                    throat.Drive = 1;
                    SoundLayer breath = Hiss(SoundSource::PinkNoise, SoundFilter::BandPass, 900, 500, throat.Decay, -10);
                    breath.Attack = 0.06f;
                    breath.Hold = throat.Hold;
                    e.Layers = { throat, breath };
                    e.Loudness = -18;
                } },
                { "Metal", [](Dice& d, SoundEffect& e) {
                    SoundLayer ring;
                    ring.Source = SoundSource::Modes;
                    ring.Frequency = d.Octaves(500, 1400);
                    ring.Modes = { { 1, 0, d(0.5f, 1.2f) }, { 2.76f, -3, 0.6f }, { 5.4f, -7, 0.35f }, { 8.93f, -11, 0.2f }, { 1.03f, -6, 0.8f } };
                    ring.Decay = 2;
                    e.Layers = { ring, Hiss(SoundSource::Noise, SoundFilter::HighPass, 3000, 0, 0.02f, -4) };
                    e.Loudness = -18;
                } },
                { "Sparkle", [](Dice& d, SoundEffect& e) {
                    SoundLayer stars;
                    stars.Source = SoundSource::Grains;
                    stars.Frequency = d(2500, 4000);
                    stars.Density = 45;
                    stars.GrainTime = 0.25f;
                    stars.GrainSpread = 14;
                    stars.Attack = 0.02f;
                    stars.Hold = 0.2f;
                    stars.Decay = 0.7f;
                    e.Layers = { stars };
                    e.ReverbDb = -10;
                    e.Reverb = { { "Decay Time", 1.4f } };
                    e.Loudness = -24;
                } },
            };
            return presets;
        }
    }

    std::vector<std::string> SoundEffectPresetNames()
    {
        std::vector<std::string> names;
        for (const auto& [name, make] : Presets())
            names.push_back(name);
        return names;
    }

    bool MakeSoundEffect(const std::string& preset, uint32_t seed, SoundEffect& outEffect)
    {
        for (const auto& [name, make] : Presets())
            if (preset == name)
            {
                outEffect = {};
                outEffect.Name = preset;
                outEffect.Seed = seed;
                Dice dice(seed);
                make(dice, outEffect);
                return true;
            }
        return false;
    }

    SoundEffect MutateSoundEffect(const SoundEffect& effect, float amount, uint32_t seed)
    {
        SoundEffect out = effect;
        out.Seed = effect.Seed * 31u + seed;
        out.Variant = effect.Variant + seed;
        Dice dice(seed * 7919u + effect.Seed);
        // One change of pitch and speed for the whole sound (its layers belong together), then each number a little on its own.
        out.Pitch += dice(-12.0f, 12.0f) * amount;
        out.Speed *= std::exp2(dice(-1.0f, 1.0f) * amount);
        for (SoundLayer& layer : out.Layers)
        {
            for (const LayerField& field : kLayerFields)
            {
                float& value = layer.*field.Member;
                const float by = dice(-1.0f, 1.0f) * amount;
                if (value == 0.0f && field.How != Vary::Decibels)
                    continue; // (off stays off)
                switch (field.How)
                {
                case Vary::Ratio: value *= std::exp2(by * (field.Member == &SoundLayer::Frequency || field.Member == &SoundLayer::EndFrequency || field.Member == &SoundLayer::Speed ? 0.25f : 1.0f)); break;
                case Vary::Decibels: value += by * 12.0f; break;
                case Vary::Unit: value += by * 0.5f; break;
                case Vary::No: break;
                }
                value = std::clamp(value, field.Min, field.Max);
            }
            for (SoundMode& mode : layer.Modes)
            {
                mode.Ratio *= std::exp2(dice(-0.2f, 0.2f) * amount);
                mode.Decay *= std::exp2(dice(-1.0f, 1.0f) * amount);
            }
        }
        return out;
    }

    // ---- Text -------------------------------------------------------------------------------------------------------------------

    namespace
    {
        struct TextError : std::runtime_error { using std::runtime_error::runtime_error; };
        [[noreturn]] void Fail(const std::string& where, const std::string& what) { throw TextError(where.empty() ? what : where + ": " + what); }
        template <typename T>
        T Get(const YAML::Node& node, const std::string& where)
        {
            try { return node.as<T>(); }
            catch (const YAML::Exception&) { Fail(where, "the value cannot be read"); }
        }
        float GetNumber(const YAML::Node& node, float min, float max, const std::string& where)
        {
            const float value = Get<float>(node, where);
            if (!(value >= min && value <= max))
            {
                char text[96];
                std::snprintf(text, sizeof(text), "%g is not between %g and %g", value, min, max);
                Fail(where, text);
            }
            return value;
        }
        template <typename Enum, size_t Count>
        Enum GetName(const YAML::Node& node, const char* const (&names)[Count], const std::string& where)
        {
            const std::string name = Get<std::string>(node, where);
            for (size_t i = 0; i < Count; ++i)
                if (name == names[i])
                    return static_cast<Enum>(i);
            Fail(where, "'" + name + "' is not known");
        }

        void ReadLayer(const YAML::Node& node, SoundLayer& layer, const std::string& where)
        {
            if (!node.IsMap())
                Fail(where, "a layer is a list of 'Name: value'");
            for (const auto& entry : node)
            {
                const std::string key = Get<std::string>(entry.first, where), at = where + " > " + key;
                const YAML::Node& value = entry.second;
                bool known = true;
                if (key == "Source")
                    layer.Source = GetName<SoundSource>(value, kSources, at);
                else if (key == "Filter")
                    layer.Filter = GetName<SoundFilter>(value, kFilters, at);
                else if (key == "Arpeggio")
                    layer.Arpeggio = Get<std::vector<float>>(value, at);
                else if (key == "File")
                {
                    layer.Files.clear();
                    // a.wav   or   [a.wav, b.wav, [takes.wav, 4.42]] with the second it starts at
                    if (!value.IsSequence())
                        layer.Files.push_back({ Get<std::string>(value, at), 0.0f });
                    else
                        for (const YAML::Node& item : value)
                        {
                            if (item.IsSequence() && item.size() != 2)
                                Fail(at, "a recording is its path, or [path, seconds]");
                            if (item.IsSequence())
                                layer.Files.push_back({ Get<std::string>(item[0], at), GetNumber(item[1], 0, 36000, at) });
                            else
                                layer.Files.push_back({ Get<std::string>(item, at), 0.0f });
                        }
                }
                else if (key == "Modes" || key == "Formants")
                {
                    layer.Modes.clear();
                    if (key == "Formants")
                        layer.Formants.clear();
                    if (!value.IsSequence())
                        Fail(at, "a list of [a, b, c] is expected");
                    for (const YAML::Node& item : value)
                    {
                        const std::vector<float> numbers = Get<std::vector<float>>(item, at);
                        if (numbers.size() != 3)
                            Fail(at, key == "Modes" ? "a mode is [ratio, dB, decay]" : "a formant is [Hz, Q, dB]");
                        if (key == "Modes")
                            layer.Modes.push_back({ numbers[0], numbers[1], numbers[2] });
                        else
                            layer.Formants.push_back({ numbers[0], numbers[1], numbers[2] });
                    }
                }
                else
                {
                    known = false;
                    for (const LayerField& field : kLayerFields)
                        if (key == field.Name)
                        {
                            layer.*field.Member = GetNumber(value, field.Min, field.Max, at);
                            known = true;
                        }
                    for (const IntField& field : kLayerInts)
                        if (key == field.Name)
                        {
                            layer.*field.Member = static_cast<int32_t>(GetNumber(value, static_cast<float>(field.Min), static_cast<float>(field.Max), at));
                            known = true;
                        }
                    for (const BoolField& field : kLayerBools)
                        if (key == field.Name)
                        {
                            layer.*field.Member = Get<bool>(value, at);
                            known = true;
                        }
                }
                if (!known)
                    Fail(where, "a layer has no setting '" + key + "'");
            }
            if (layer.Source == SoundSource::Modes && layer.Modes.empty())
                Fail(where, "the source Modes needs its Modes list");
            if (layer.Source == SoundSource::Recording && layer.Files.empty())
                Fail(where, "the source Recording needs its File");
        }

        std::vector<std::pair<std::string, float>> ReadParameters(const YAML::Node& map, AudioEffectType type, const std::string& where)
        {
            std::vector<std::pair<std::string, float>> out;
            for (const auto& entry : map)
            {
                const std::string name = Get<std::string>(entry.first, where);
                if (FindAudioEffectParameter(type, name) < 0)
                    Fail(where, "the " + std::string(AudioEffectTypeToString(type)) + " effect has no parameter '" + name + "'");
                out.emplace_back(name, Get<float>(entry.second, where + " > " + name));
            }
            return out;
        }

        void ReadEffect(const YAML::Node& node, SoundEffect& effect, const std::vector<SoundEffect>& bank, const std::string& where)
        {
            if (!node.IsMap())
                Fail(where, "a sound is a list of 'Name: value'");
            const std::string name = effect.Name;
            if (const YAML::Node seed = node["Seed"])
                effect.Seed = Get<uint32_t>(seed, where + " > Seed");
            if (const YAML::Node preset = node["Preset"])
            {
                const std::string which = Get<std::string>(preset, where + " > Preset");
                if (!MakeSoundEffect(which, effect.Seed, effect))
                    Fail(where, "there is no preset '" + which + "'");
            }
            if (const YAML::Node like = node["Like"])
            {
                const std::string which = Get<std::string>(like, where + " > Like");
                const auto found = std::find_if(bank.begin(), bank.end(), [&](const SoundEffect& other) { return other.Name == which; });
                if (found == bank.end())
                    Fail(where, "there is no sound '" + which + "' before this one");
                const uint32_t seed = effect.Seed;
                effect = *found;
                if (node["Seed"])
                    effect.Seed = seed;
                effect.Variants = 1;
            }
            effect.Name = name;
            for (const auto& entry : node)
            {
                const std::string key = Get<std::string>(entry.first, where), at = where + (where.empty() ? "" : " > ") + key;
                const YAML::Node& value = entry.second;
                if (key == "Seed" || key == "Preset" || key == "Like")
                    continue;
                bool known = true;
                if (key == "Name")
                    effect.Name = Get<std::string>(value, at);
                else if (key == "Stereo")
                    effect.Stereo = Get<bool>(value, at);
                else if (key == "Loop")
                    effect.Loop = Get<bool>(value, at);
                else if (key == "Variants")
                    effect.Variants = static_cast<int32_t>(GetNumber(value, 1, 32, at));
                else if (key == "Reverb")
                {
                    if (!value.IsMap())
                        Fail(at, "{ Send: -12, Decay Time: 1.2 } is expected");
                    YAML::Node parameters = YAML::Clone(value);
                    effect.ReverbDb = parameters["Send"] ? Get<float>(parameters["Send"], at) : -12.0f;
                    parameters.remove("Send");
                    effect.Reverb = ReadParameters(parameters, AudioEffectType::Reverb, at);
                }
                else if (key == "Effects")
                {
                    effect.Effects.clear();
                    for (const YAML::Node& item : value)
                    {
                        if (!item.IsMap() || item.size() != 1)
                            Fail(at, "an effect is its name and its settings: '- Chorus: { Rate: 0.6 }'");
                        const std::string which = Get<std::string>(item.begin()->first, at);
                        MusicEffect one;
                        one.Type = AudioEffectTypeFromString(which);
                        if (AudioEffectTypeToString(one.Type) != which || one.Type == AudioEffectType::ConvolutionReverb || one.Type == AudioEffectType::AcousticReverb)
                            Fail(at, "a sound has no effect '" + which + "'");
                        one.Parameters = ReadParameters(item.begin()->second, one.Type, at + " > " + which);
                        effect.Effects.push_back(std::move(one));
                    }
                }
                else if (key == "Layers")
                {
                    if (!value.IsSequence())
                        Fail(at, "a list of layers is expected");
                    effect.Layers.clear();
                    for (const YAML::Node& item : value)
                    {
                        SoundLayer layer;
                        ReadLayer(item, layer, at + " > " + std::to_string(effect.Layers.size() + 1));
                        effect.Layers.push_back(std::move(layer));
                    }
                }
                else
                {
                    known = false;
                    for (const EffectField& field : kEffectFields)
                        if (key == field.Name)
                        {
                            effect.*field.Member = GetNumber(value, field.Min, field.Max, at);
                            known = true;
                        }
                }
                if (!known)
                    Fail(where, "a sound has no setting '" + key + "'");
            }
            if (effect.Layers.empty())
                Fail(where, "a sound has Layers, a Preset or a sound it is Like");
        }

        std::string FloatText(float value)
        {
            for (int digits = 4; digits <= 9; ++digits)
            {
                char text[40];
                std::snprintf(text, sizeof(text), "%.*g", digits, value);
                if (std::strtof(text, nullptr) == value)
                    return text;
            }
            return "0";
        }
    }

    bool ParseSoundEffects(const std::string& text, std::vector<SoundEffect>& outEffects, std::string& outError)
    {
        try
        {
            const YAML::Node root = YAML::Load(text);
            std::vector<SoundEffect> effects;
            if (root.IsMap() && root["Sounds"])
            {
                if (root.size() != 1 || !root["Sounds"].IsMap())
                    Fail("", "a bank is 'Sounds:' and its sounds by name, nothing else");
                for (const auto& entry : root["Sounds"])
                {
                    SoundEffect effect;
                    effect.Name = Get<std::string>(entry.first, "Sounds");
                    if (std::any_of(effects.begin(), effects.end(), [&](const SoundEffect& other) { return other.Name == effect.Name; }))
                        Fail("Sounds", "two sounds are called '" + effect.Name + "'");
                    ReadEffect(entry.second, effect, effects, effect.Name);
                    effects.push_back(std::move(effect));
                }
            }
            else
            {
                SoundEffect effect;
                ReadEffect(root, effect, effects, "");
                effects.push_back(std::move(effect));
            }
            outEffects = std::move(effects);
            return true;
        }
        catch (const std::exception& e)
        {
            outError = e.what();
            return false;
        }
    }

    bool LoadSoundEffects(const std::filesystem::path& path, std::vector<SoundEffect>& outEffects, std::string& outError)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            outError = "Cannot open " + path.string();
            return false;
        }
        std::stringstream text;
        text << file.rdbuf();
        if (!ParseSoundEffects(text.str(), outEffects, outError))
        {
            outError = path.filename().string() + ": " + outError;
            return false;
        }
        if (outEffects.size() == 1 && outEffects[0].Name.empty())
            outEffects[0].Name = path.stem().string();
        for (SoundEffect& effect : outEffects)
            effect.Folder = path.parent_path();
        return true;
    }

    std::string SoundEffectText(const std::vector<SoundEffect>& effects)
    {
        YAML::Emitter out;
        const SoundEffect plain;
        const SoundLayer plainLayer;
        auto parameters = [&](const std::vector<std::pair<std::string, float>>& list)
        {
            for (const auto& [name, value] : list)
                out << YAML::Key << name << YAML::Value << FloatText(value);
        };
        out << YAML::BeginMap << YAML::Key << "Sounds" << YAML::Value << YAML::BeginMap;
        for (const SoundEffect& effect : effects)
        {
            out << YAML::Key << effect.Name << YAML::Value << YAML::BeginMap;
            if (effect.Seed != plain.Seed)
                out << YAML::Key << "Seed" << YAML::Value << effect.Seed;
            for (const EffectField& field : kEffectFields)
                if (effect.*field.Member != plain.*field.Member)
                    out << YAML::Key << field.Name << YAML::Value << FloatText(effect.*field.Member);
            if (effect.Stereo)
                out << YAML::Key << "Stereo" << YAML::Value << true;
            if (effect.Loop)
                out << YAML::Key << "Loop" << YAML::Value << true;
            if (effect.Variants != 1)
                out << YAML::Key << "Variants" << YAML::Value << effect.Variants;
            if (effect.ReverbDb > AudioDSP::kSilenceDb)
            {
                out << YAML::Key << "Reverb" << YAML::Value << YAML::Flow << YAML::BeginMap << YAML::Key << "Send" << YAML::Value << FloatText(effect.ReverbDb);
                parameters(effect.Reverb);
                out << YAML::EndMap << YAML::Block;
            }
            if (!effect.Effects.empty())
            {
                out << YAML::Key << "Effects" << YAML::Value << YAML::BeginSeq;
                for (const MusicEffect& one : effect.Effects)
                {
                    out << YAML::BeginMap << YAML::Key << std::string(AudioEffectTypeToString(one.Type)) << YAML::Value << YAML::Flow << YAML::BeginMap;
                    parameters(one.Parameters);
                    out << YAML::EndMap << YAML::EndMap << YAML::Block;
                }
                out << YAML::EndSeq;
            }
            out << YAML::Key << "Layers" << YAML::Value << YAML::BeginSeq;
            for (const SoundLayer& layer : effect.Layers)
            {
                out << YAML::Flow << YAML::BeginMap << YAML::Key << "Source" << YAML::Value << kSources[static_cast<size_t>(layer.Source)];
                if (layer.Filter != SoundFilter::None)
                    out << YAML::Key << "Filter" << YAML::Value << kFilters[static_cast<size_t>(layer.Filter)];
                for (const LayerField& field : kLayerFields)
                    if (layer.*field.Member != plainLayer.*field.Member)
                        out << YAML::Key << field.Name << YAML::Value << FloatText(layer.*field.Member);
                for (const IntField& field : kLayerInts)
                    if (layer.*field.Member != plainLayer.*field.Member)
                        out << YAML::Key << field.Name << YAML::Value << layer.*field.Member;
                for (const BoolField& field : kLayerBools)
                    if (layer.*field.Member)
                        out << YAML::Key << field.Name << YAML::Value << true;
                auto numbers = [&](std::initializer_list<float> list)
                {
                    out << YAML::BeginSeq;
                    for (float value : list)
                        out << FloatText(value);
                    out << YAML::EndSeq;
                };
                if (!layer.Files.empty())
                {
                    out << YAML::Key << "File" << YAML::Value << YAML::BeginSeq;
                    for (const SoundFile& file : layer.Files)
                        if (file.From > 0.0f)
                            out << YAML::BeginSeq << file.Path << FloatText(file.From) << YAML::EndSeq;
                        else
                            out << file.Path;
                    out << YAML::EndSeq;
                }
                if (!layer.Arpeggio.empty())
                {
                    out << YAML::Key << "Arpeggio" << YAML::Value << YAML::BeginSeq;
                    for (float value : layer.Arpeggio)
                        out << FloatText(value);
                    out << YAML::EndSeq;
                }
                if (!layer.Formants.empty())
                {
                    out << YAML::Key << "Formants" << YAML::Value << YAML::BeginSeq;
                    for (const SoundFormant& formant : layer.Formants)
                        numbers({ formant.Frequency, formant.Q, formant.Db });
                    out << YAML::EndSeq;
                }
                if (!layer.Modes.empty())
                {
                    out << YAML::Key << "Modes" << YAML::Value << YAML::BeginSeq;
                    for (const SoundMode& mode : layer.Modes)
                        numbers({ mode.Ratio, mode.Db, mode.Decay });
                    out << YAML::EndSeq;
                }
                out << YAML::EndMap << YAML::Block;
            }
            out << YAML::EndSeq << YAML::EndMap;
        }
        out << YAML::EndMap << YAML::EndMap;
        return std::string(out.c_str()) + "\n";
    }
}
