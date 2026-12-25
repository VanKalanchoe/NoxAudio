#include "NoxAudio/AudioEffects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>

#include "AudioLogInternal.h"
#include "NoxAudio/AudioClip.h"
#include "NoxAudio/AudioDSP.h"

namespace NoxAudio
{
    using namespace AudioDSP;

    namespace
    {
        constexpr uint32_t kMax = AudioEffect::MaxFrames;
        using Complex = std::complex<float>;

        AudioEffectParameterInfo P(const char* name, float min, float max, float value, const char* unit = "", bool logarithmic = false)
        {
            AudioEffectParameterInfo info;
            info.Name = name;
            info.Min = min;
            info.Max = max;
            info.Default = value;
            info.Unit = unit;
            info.Logarithmic = logarithmic;
            return info;
        }
        AudioEffectParameterInfo Toggle(const char* name, bool value)
        {
            AudioEffectParameterInfo info = P(name, 0.0f, 1.0f, value ? 1.0f : 0.0f);
            info.Toggle = true;
            return info;
        }
        AudioEffectParameterInfo Choice(const char* name, std::vector<std::string> options, int32_t value = 0)
        {
            AudioEffectParameterInfo info = P(name, 0.0f, static_cast<float>(options.size() - 1), static_cast<float>(value));
            info.Options = std::move(options);
            return info;
        }

        std::vector<AudioEffectInfo> BuildInfos()
        {
            std::vector<AudioEffectInfo> infos(static_cast<size_t>(AudioEffectType::Count));
            auto set = [&](AudioEffectType type, const char* name, const char* description, std::vector<AudioEffectParameterInfo> parameters)
                -> AudioEffectInfo&
            {
                AudioEffectInfo& info = infos[static_cast<size_t>(type)];
                info.Type = type;
                info.Name = name;
                info.Description = description;
                info.Parameters = std::move(parameters);
                return info;
            };
            set(AudioEffectType::EQ, "EQ", "Four-band equalizer: a low shelf, two peaks, a high shelf.",
                { P("Low Frequency", 20.0f, 1000.0f, 100.0f, "Hz", true), P("Low Gain", -24.0f, 24.0f, 0.0f, "dB"),
                  P("Low Mid Frequency", 80.0f, 5000.0f, 500.0f, "Hz", true), P("Low Mid Gain", -24.0f, 24.0f, 0.0f, "dB"), P("Low Mid Q", 0.1f, 10.0f, 1.0f, "", true),
                  P("High Mid Frequency", 400.0f, 16000.0f, 2500.0f, "Hz", true), P("High Mid Gain", -24.0f, 24.0f, 0.0f, "dB"), P("High Mid Q", 0.1f, 10.0f, 1.0f, "", true),
                  P("High Frequency", 1000.0f, 20000.0f, 8000.0f, "Hz", true), P("High Gain", -24.0f, 24.0f, 0.0f, "dB"),
                  P("Output", -24.0f, 24.0f, 0.0f, "dB") });
            set(AudioEffectType::Filter, "Filter", "Low / high / band pass filter (12 dB per octave). A snapshot's muffle: Pause, Underwater.",
                { Choice("Type", { "Low Pass", "High Pass", "Band Pass" }), P("Frequency", 20.0f, 20000.0f, 20000.0f, "Hz", true),
                  P("Resonance", 0.1f, 10.0f, 0.707f, "", true) });
            set(AudioEffectType::Compressor, "Compressor", "Turns loud parts down. With a sidechain bus, that bus's level turns this one down (ducking).",
                { P("Threshold", -60.0f, 0.0f, -20.0f, "dB"), P("Ratio", 1.0f, 20.0f, 4.0f, ":1", true), P("Knee", 0.0f, 24.0f, 6.0f, "dB"),
                  P("Attack", 0.1f, 200.0f, 10.0f, "ms", true), P("Release", 5.0f, 2000.0f, 100.0f, "ms", true), P("Makeup", 0.0f, 24.0f, 0.0f, "dB"),
                  P("Mix", 0.0f, 1.0f, 1.0f), Choice("Detector", { "Peak", "RMS" }) }).Sidechain = true;
            infos[static_cast<size_t>(AudioEffectType::Compressor)].ReportsGainReduction = true;
            set(AudioEffectType::Limiter, "Limiter", "Look-ahead brickwall limiter: nothing passes the ceiling. Master's last effect.",
                { P("Input Gain", -12.0f, 24.0f, 0.0f, "dB"), P("Ceiling", -24.0f, 0.0f, -0.3f, "dB"), P("Release", 1.0f, 1000.0f, 50.0f, "ms", true),
                  P("Lookahead", 0.5f, 10.0f, 5.0f, "ms") }).ReportsGainReduction = true;
            set(AudioEffectType::Gate, "Gate", "Silences the signal while it is below the threshold.",
                { P("Threshold", -90.0f, 0.0f, -50.0f, "dB"), P("Attack", 0.1f, 100.0f, 1.0f, "ms", true), P("Hold", 0.0f, 1000.0f, 50.0f, "ms"),
                  P("Release", 5.0f, 2000.0f, 100.0f, "ms", true), P("Range", -90.0f, 0.0f, -90.0f, "dB") }).Sidechain = true;
            infos[static_cast<size_t>(AudioEffectType::Gate)].ReportsGainReduction = true;
            set(AudioEffectType::Delay, "Delay", "Stereo delay (echo) with damped feedback.",
                { Choice("Mode", { "Normal", "Ping Pong", "Cross" }), P("Time Left", 1.0f, 2000.0f, 300.0f, "ms", true), P("Time Right", 1.0f, 2000.0f, 400.0f, "ms", true),
                  P("Feedback", 0.0f, 0.95f, 0.4f), P("Damping", 500.0f, 20000.0f, 8000.0f, "Hz", true),
                  P("Wet", kSilenceDb, 12.0f, -6.0f, "dB"), P("Dry", kSilenceDb, 12.0f, 0.0f, "dB") });
            set(AudioEffectType::Reverb, "Reverb", "Algorithmic room: early reflections and a diffuse tail.",
                { P("Pre-Delay", 0.0f, 200.0f, 10.0f, "ms"), P("Decay Time", 0.1f, 20.0f, 1.8f, "s", true), P("HF Ratio", 0.1f, 1.0f, 0.5f),
                  P("Room Size", 0.0f, 1.0f, 0.6f), P("Diffusion", 0.0f, 1.0f, 0.8f), P("Early Level", kSilenceDb, 12.0f, -6.0f, "dB"),
                  P("Width", 0.0f, 1.0f, 1.0f), P("Wet", kSilenceDb, 12.0f, -6.0f, "dB"), P("Dry", kSilenceDb, 12.0f, 0.0f, "dB") });
            set(AudioEffectType::ConvolutionReverb, "Convolution Reverb", "A recorded space: the sound convolved with an impulse response clip.",
                { P("Pre-Delay", 0.0f, 200.0f, 0.0f, "ms"), P("Wet", kSilenceDb, 12.0f, -6.0f, "dB"), P("Dry", kSilenceDb, 12.0f, 0.0f, "dB"),
                  Toggle("Normalize", true) }).ImpulseResponse = true;
            set(AudioEffectType::Chorus, "Chorus", "Three modulated voices per side: a wider, thicker sound.",
                { P("Rate", 0.01f, 10.0f, 0.8f, "Hz", true), P("Depth", 0.0f, 20.0f, 3.0f, "ms"), P("Delay", 1.0f, 40.0f, 15.0f, "ms"),
                  P("Feedback", -0.9f, 0.9f, 0.0f), P("Spread", 0.0f, 1.0f, 1.0f), P("Mix", 0.0f, 1.0f, 0.5f) });
            set(AudioEffectType::Flanger, "Flanger", "A short modulated delay with feedback: the jet sweep.",
                { P("Rate", 0.01f, 10.0f, 0.25f, "Hz", true), P("Depth", 0.0f, 10.0f, 2.0f, "ms"), P("Delay", 0.1f, 10.0f, 1.0f, "ms"),
                  P("Feedback", -0.95f, 0.95f, 0.6f), P("Spread", 0.0f, 1.0f, 0.5f), P("Mix", 0.0f, 1.0f, 0.5f) });
            set(AudioEffectType::Phaser, "Phaser", "Swept all-pass stages: moving notches.",
                { P("Rate", 0.01f, 10.0f, 0.5f, "Hz", true), P("Depth", 0.0f, 1.0f, 0.8f), P("Frequency", 100.0f, 5000.0f, 800.0f, "Hz", true),
                  P("Feedback", -0.95f, 0.95f, 0.5f), Choice("Stages", { "2", "4", "6", "8", "12" }, 1), P("Spread", 0.0f, 1.0f, 0.5f),
                  P("Mix", 0.0f, 1.0f, 0.5f) });
            set(AudioEffectType::Distortion, "Distortion", "Waveshaping, oversampled 2x: soft / hard clip, foldback, tube.",
                { Choice("Type", { "Soft Clip", "Hard Clip", "Foldback", "Tube" }), P("Drive", 0.0f, 48.0f, 12.0f, "dB"),
                  P("Tone", 500.0f, 20000.0f, 8000.0f, "Hz", true), P("Output", -48.0f, 12.0f, -6.0f, "dB"), P("Mix", 0.0f, 1.0f, 1.0f) });
            set(AudioEffectType::Bitcrusher, "Bitcrusher", "Fewer bits, a lower sample rate: lo-fi.",
                { P("Bits", 1.0f, 24.0f, 8.0f), P("Sample Rate", 500.0f, 48000.0f, 8000.0f, "Hz", true), P("Mix", 0.0f, 1.0f, 1.0f) });
            set(AudioEffectType::AcousticReverb, "Acoustic Reverb",
                "The reverb of the place the listener is in, from the level's geometry (Steam Audio): baked in Acoustic Probe Volumes, or\n"
                "traced in real time (Mixer > Acoustics > Listener Reverb). Put it on a bus that sounds are sent to, like a Reverb bus.",
                { P("Wet", kSilenceDb, 12.0f, 0.0f, "dB"), P("Dry", kSilenceDb, 12.0f, kSilenceDb, "dB"), Toggle("HRTF", false) });
            set(AudioEffectType::AutoPan, "Auto-Pan", "Moves the sound (its two sides together) left and right.",
                { P("Rate", 0.01f, 10.0f, 1.2f, "Hz", true), P("Depth", 0.0f, 1.0f, 0.75f), P("Phase", 0.0f, 1.0f, 0.0f) });
            set(AudioEffectType::Butter, "Butter", "Warm analog tape saturation, soft-knee glue compression, and silky analog tone.",
                { P("Warmth", 0.0f, 1.0f, 0.55f), P("Glue", 0.0f, 1.0f, 0.45f),
                  P("Tone", 800.0f, 16000.0f, 7500.0f, "Hz", true), P("Mix", 0.0f, 1.0f, 0.85f),
                  P("Output", -12.0f, 6.0f, 0.0f, "dB") });
            set(AudioEffectType::Stutter, "Stutter", "BPM-synced rhythmic gate and beat-repeat slicer.",
                { Choice("Division", { "1/2", "1/4", "1/8", "1/16", "1/32" }, 2),
                  P("Gate", 0.05f, 1.0f, 0.55f), P("Repeat", 0.0f, 1.0f, 0.65f),
                  P("Mix", 0.0f, 1.0f, 0.80f), P("BPM", 40.0f, 240.0f, 120.0f, "BPM") });
            set(AudioEffectType::Maximizer, "Maximizer", "Multiband warmth, punch, and air exciter with soft-clip maximizer.",
                { P("Amount", 0.0f, 1.0f, 0.55f), Choice("Preset", { "A Warm", "B Bright", "C Punch", "D Huge" }, 0),
                  P("Mix", 0.0f, 1.0f, 1.0f), P("Output", -12.0f, 6.0f, 0.0f, "dB") });
            set(AudioEffectType::TapeStop, "Tape Stop", "Vinyl and tape pitch-down brake, half-speed slicer, and rhythmic pitch dip.",
                { Choice("Mode", { "Half Speed", "Tape Brake", "Vinyl Dip" }, 0), P("Rate", 0.25f, 4.0f, 1.0f, "Hz", true),
                  P("Depth", 0.0f, 1.0f, 0.75f), P("Mix", 0.0f, 1.0f, 0.85f) });
            set(AudioEffectType::StereoShaper, "Stereo Shaper", "Mid/Side stereo width, Haas micro-delay spread, and balance enhancer.",
                { P("Width", 0.0f, 2.0f, 1.35f), P("Spread", 0.0f, 25.0f, 6.0f, "ms"),
                  P("Balance", -1.0f, 1.0f, 0.0f), P("Mix", 0.0f, 1.0f, 1.0f) });
            set(AudioEffectType::Transient, "Transient", "Transient processor that boosts or softens attack punch and sustain body.",
                { P("Attack", -1.0f, 1.0f, 0.55f), P("Sustain", -1.0f, 1.0f, 0.0f),
                  P("Mix", 0.0f, 1.0f, 1.0f), P("Output", -12.0f, 6.0f, 0.0f, "dB") });
            set(AudioEffectType::Formant, "Formant", "Talking vowel formant filter morphing across A-E-I-O-U.",
                { P("Vowel", 0.0f, 4.0f, 1.5f), P("Resonance", 1.0f, 12.0f, 5.0f),
                  P("Mix", 0.0f, 1.0f, 0.75f), P("Output", -12.0f, 6.0f, 0.0f, "dB") });
            set(AudioEffectType::Tremolo, "Tremolo", "BPM-synced rhythmic amplitude chop with selectable wave shape and stereo phase spread.",
                { P("Rate", 0.25f, 16.0f, 4.0f, "Hz", true), P("Depth", 0.0f, 1.0f, 0.70f),
                  Choice("Shape", { "Sine", "Triangle", "Square", "Ramp" }, 0), P("Spread", 0.0f, 1.0f, 0.0f) });
            return infos;
        }

        const std::vector<AudioEffectInfo>& Infos()
        {
            static const std::vector<AudioEffectInfo> infos = BuildInfos();
            return infos;
        }

        bool SmoothTowards(float& current, float target, float k, bool logarithmic)
        {
            if (current == target)
                return false;
            if (logarithmic && current > 0.0f && target > 0.0f)
            {
                const float next = current * std::pow(target / current, k);
                current = std::fabs(std::log2(target / next)) < 1e-3f ? target : next;
            }
            else
            {
                const float next = current + (target - current) * k;
                current = std::fabs(target - next) < 1e-4f * std::max(1.0f, std::fabs(target)) ? target : next;
            }
            return true;
        }

        float BlockSmoothing(uint32_t frames, float sampleRate) { return 1.0f - std::exp(-static_cast<float>(frames) / (0.02f * sampleRate)); }

        struct GainRamp
        {
            Ramp R;
            float Begin(float db, float& start, uint32_t frames) { return R.Begin(DbToGain(db), start, frames); }
            float BeginLinear(float gain, float& start, uint32_t frames) { return R.Begin(gain, start, frames); }
        };

        class EqEffect final : public AudioEffect
        {
            enum { LowFrequency, LowGain, LowMidFrequency, LowMidGain, LowMidQ, HighMidFrequency, HighMidGain, HighMidQ, HighFrequency, HighGain, Output };

        public:
            explicit EqEffect(float sampleRate) : AudioEffect(AudioEffectType::EQ, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                bool changed = !m_Started;
                for (uint32_t i = 0; i < Output; ++i)
                {
                    const bool logarithmic = i == LowFrequency || i == LowMidFrequency || i == HighMidFrequency || i == HighFrequency || i == LowMidQ || i == HighMidQ;
                    changed |= SmoothTowards(m_Current[i], Value(i), k, logarithmic);
                }
                m_Started = true;
                if (changed)
                {
                    for (Biquad* bands : { m_Bands[0], m_Bands[1] })
                    {
                        bands[0].Set(BiquadType::LowShelf, m_Current[LowFrequency], 0.707f, m_Current[LowGain], m_SampleRate);
                        bands[1].Set(BiquadType::Peak, m_Current[LowMidFrequency], m_Current[LowMidQ], m_Current[LowMidGain], m_SampleRate);
                        bands[2].Set(BiquadType::Peak, m_Current[HighMidFrequency], m_Current[HighMidQ], m_Current[HighMidGain], m_SampleRate);
                        bands[3].Set(BiquadType::HighShelf, m_Current[HighFrequency], 0.707f, m_Current[HighGain], m_SampleRate);
                    }
                }
                float gain;
                const float step = m_Output.Begin(Value(Output), gain, frames);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    gain += step;
                    float l = left[n], r = right[n];
                    for (uint32_t b = 0; b < 4; ++b)
                    {
                        l = m_Bands[0][b].Process(l);
                        r = m_Bands[1][b].Process(r);
                    }
                    left[n] = l * gain;
                    right[n] = r * gain;
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Started = false;
                std::fill(std::begin(m_Current), std::end(m_Current), 0.0f);
                m_Output = {};
            }
            void Reset() override
            {
                for (auto& bands : m_Bands)
                    for (Biquad& band : bands)
                        band.Reset();
            }

        private:
            Biquad m_Bands[2][4];
            float m_Current[Output] = {};
            bool m_Started = false;
            GainRamp m_Output;
        };

        class FilterEffect final : public AudioEffect
        {
            enum { Type, Frequency, Resonance };

        public:
            explicit FilterEffect(float sampleRate) : AudioEffect(AudioEffectType::Filter, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const BiquadType type = std::array{ BiquadType::LowPass, BiquadType::HighPass, BiquadType::BandPass }[std::clamp(static_cast<int>(Value(Type)), 0, 2)];
                if (type != m_Type)
                {
                    m_Type = type;
                    Reset();
                }
                float from, to;
                m_Frequency.Begin(Value(Frequency), m_SampleRate, from, to);
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                m_Started = true;
                SmoothTowards(m_Q, Value(Resonance), k, true);
                for (uint32_t start = 0; start < frames; start += kCoefficientStep)
                {
                    const uint32_t end = std::min(frames, start + kCoefficientStep);
                    const float frequency = FrequencyRamp::At(from, to, static_cast<float>(end) / static_cast<float>(frames));
                    m_Filters[0].Set(type, frequency, m_Q, 0.0f, m_SampleRate);
                    m_Filters[1].B0 = m_Filters[0].B0; m_Filters[1].B1 = m_Filters[0].B1; m_Filters[1].B2 = m_Filters[0].B2;
                    m_Filters[1].A1 = m_Filters[0].A1; m_Filters[1].A2 = m_Filters[0].A2;
                    for (uint32_t n = start; n < end; ++n)
                    {
                        left[n] = m_Filters[0].Process(left[n]);
                        right[n] = m_Filters[1].Process(right[n]);
                    }
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Started = false;
                m_Frequency = {};
                m_Type = BiquadType::LowPass;
                m_Q = 0.707f;
                m_Filters[0] = {};
                m_Filters[1] = {};
            }
            void Reset() override
            {
                m_Filters[0].Reset();
                m_Filters[1].Reset();
            }

        private:
            Biquad m_Filters[2];
            BiquadType m_Type = BiquadType::LowPass;
            FrequencyRamp m_Frequency;
            float m_Q = 0.707f;
            bool m_Started = false;
        };

        class CompressorEffect final : public AudioEffect
        {
            enum { Threshold, Ratio, Knee, Attack, Release, Makeup, Mix, Detector };

        public:
            explicit CompressorEffect(float sampleRate) : AudioEffect(AudioEffectType::Compressor, sampleRate) {}

            static float GainComputer(float x, float threshold, float ratio, float knee)
            {
                const float over = x - threshold;
                if (2.0f * over < -knee)
                    return x;
                if (knee > 0.0f && 2.0f * std::fabs(over) <= knee)
                {
                    const float t = over + 0.5f * knee;
                    return x + (1.0f / ratio - 1.0f) * t * t / (2.0f * knee);
                }
                return threshold + over / ratio;
            }

            void Process(float* left, float* right, uint32_t frames, const float* keyLeft, const float* keyRight) override
            {
                const float threshold = Value(Threshold);
                const float ratio = std::max(Value(Ratio), 1.0f);
                const float knee = std::max(Value(Knee), 0.0f);
                const float attack = SmoothingCoefficient(Value(Attack) * 0.001f, m_SampleRate);
                const float release = SmoothingCoefficient(Value(Release) * 0.001f, m_SampleRate);
                const float rmsCoefficient = SmoothingCoefficient(0.01f, m_SampleRate);
                const bool rms = Value(Detector) >= 0.5f;
                const float* kl = keyLeft ? keyLeft : left;
                const float* kr = keyRight ? keyRight : (keyLeft ? keyLeft : right);
                float makeup, mix;
                const float makeupStep = m_Makeup.Begin(Value(Makeup), makeup, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                float deepest = 0.0f;
                for (uint32_t n = 0; n < frames; ++n)
                {
                    makeup += makeupStep;
                    mix += mixStep;
                    float level = std::max(std::fabs(kl[n]), std::fabs(kr[n]));
                    if (rms)
                    {
                        m_Power = rmsCoefficient * m_Power + (1.0f - rmsCoefficient) * level * level;
                        level = std::sqrt(m_Power);
                    }
                    const float x = LinearToDb(level);
                    const float reduction = GainComputer(x, threshold, ratio, knee) - x;
                    const float coefficient = reduction < m_Envelope ? attack : release;
                    m_Envelope = coefficient * m_Envelope + (1.0f - coefficient) * reduction;
                    deepest = std::min(deepest, m_Envelope);
                    const float gain = DbToLinear(m_Envelope) * makeup;
                    const float wet = mix * gain + (1.0f - mix);
                    left[n] *= wet;
                    right[n] *= wet;
                }
                m_GainReduction.store(-deepest, std::memory_order_relaxed);
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Makeup = {};
                m_Mix = {};
            }
            void Reset() override
            {
                m_Envelope = 0.0f;
                m_Power = 0.0f;
            }

        private:
            float m_Envelope = 0.0f;
            float m_Power = 0.0f;
            GainRamp m_Makeup, m_Mix;
        };

        class LimiterEffect final : public AudioEffect
        {
            enum { InputGain, Ceiling, Release, Lookahead };
            static constexpr float kMaxLookahead = 0.010f;

        public:
            explicit LimiterEffect(float sampleRate) : AudioEffect(AudioEffectType::Limiter, sampleRate)
            {
                m_Capacity = static_cast<uint32_t>(std::ceil(kMaxLookahead * sampleRate)) + 1;
                m_Delay[0].Resize(m_Capacity + 1);
                m_Delay[1].Resize(m_Capacity + 1);
                m_RingSize = m_Capacity + 1;
                m_MinValues.resize(m_RingSize);
                m_MinIndices.resize(m_RingSize);
                m_Box.resize(m_Capacity);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const uint32_t window = std::clamp(static_cast<uint32_t>(std::lround(Value(Lookahead) * 0.001f * m_SampleRate)), 1u, m_Capacity);
                if (window != m_Window)
                {
                    m_Window = window;
                    Reset();
                }
                const float ceiling = DbToLinear(std::min(Value(Ceiling), 0.0f));
                const float release = SmoothingCoefficient(std::max(Value(Release), 1.0f) * 0.001f, m_SampleRate);
                float input;
                const float inputStep = m_Input.Begin(Value(InputGain), input, frames);
                float lowest = 1.0f;
                for (uint32_t n = 0; n < frames; ++n)
                {
                    input += inputStep;
                    const float l = left[n] * input;
                    const float r = right[n] * input;
                    m_Delay[0].Push(l);
                    m_Delay[1].Push(r);
                    const float peak = std::max(std::fabs(l), std::fabs(r));
                    const float needed = peak > ceiling ? ceiling / peak : 1.0f;

                    const uint64_t index = m_Counter++;
                    while (m_MinCount > 0 && m_MinValues[(m_MinHead + m_MinCount - 1) % m_RingSize] >= needed)
                        --m_MinCount;
                    m_MinValues[(m_MinHead + m_MinCount) % m_RingSize] = needed;
                    m_MinIndices[(m_MinHead + m_MinCount) % m_RingSize] = index;
                    ++m_MinCount;
                    while (m_MinIndices[m_MinHead] + m_Window <= index)
                    {
                        m_MinHead = (m_MinHead + 1) % m_RingSize;
                        --m_MinCount;
                    }
                    const float held = m_MinValues[m_MinHead];

                    m_Envelope = std::min(held, release * m_Envelope + (1.0f - release));
                    m_Sum += static_cast<double>(m_Envelope) - static_cast<double>(m_Box[m_BoxPosition]);
                    m_Box[m_BoxPosition] = m_Envelope;
                    m_BoxPosition = (m_BoxPosition + 1) % m_Window;
                    const float gain = std::min(1.0f, static_cast<float>(m_Sum / static_cast<double>(m_Window)));
                    lowest = std::min(lowest, gain);
                    left[n] = m_Delay[0].Tap(m_Window) * gain;
                    right[n] = m_Delay[1].Tap(m_Window) * gain;
                }
                m_GainReduction.store(-LinearToDb(lowest), std::memory_order_relaxed);
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Input = {};
            }
            void Reset() override
            {
                m_Delay[0].Reset();
                m_Delay[1].Reset();
                m_MinHead = m_MinCount = 0;
                m_Counter = 0;
                std::fill(m_Box.begin(), m_Box.end(), 1.0f);
                m_Sum = static_cast<double>(m_Window);
                m_BoxPosition = 0;
                m_Envelope = 1.0f;
            }

        private:
            uint32_t m_Capacity = 1;
            uint32_t m_RingSize = 2;
            uint32_t m_Window = 0;
            DelayLine m_Delay[2];
            std::vector<float> m_MinValues;
            std::vector<uint64_t> m_MinIndices;
            uint32_t m_MinHead = 0, m_MinCount = 0;
            uint64_t m_Counter = 0;
            std::vector<float> m_Box;
            uint32_t m_BoxPosition = 0;
            double m_Sum = 0.0;
            float m_Envelope = 1.0f;
            GainRamp m_Input;
        };

        class GateEffect final : public AudioEffect
        {
            enum { Threshold, Attack, Hold, Release, Range };
            static constexpr float kHysteresisDb = 4.0f;

        public:
            explicit GateEffect(float sampleRate) : AudioEffect(AudioEffectType::Gate, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float* keyLeft, const float* keyRight) override
            {
                const float open = DbToLinear(Value(Threshold));
                const float close = DbToLinear(Value(Threshold) - kHysteresisDb);
                const float attack = SmoothingCoefficient(Value(Attack) * 0.001f, m_SampleRate);
                const float release = SmoothingCoefficient(Value(Release) * 0.001f, m_SampleRate);
                const float detectorRelease = SmoothingCoefficient(0.005f, m_SampleRate);
                const uint32_t hold = static_cast<uint32_t>(std::max(Value(Hold), 0.0f) * 0.001f * m_SampleRate);
                const float floor = DbToGain(Value(Range));
                const float* kl = keyLeft ? keyLeft : left;
                const float* kr = keyRight ? keyRight : (keyLeft ? keyLeft : right);
                float lowest = 1.0f;
                for (uint32_t n = 0; n < frames; ++n)
                {
                    const float level = std::max(std::fabs(kl[n]), std::fabs(kr[n]));
                    m_Detector = level > m_Detector ? level : detectorRelease * m_Detector + (1.0f - detectorRelease) * level;
                    if (m_Detector >= open)
                    {
                        m_Open = true;
                        m_HoldLeft = hold;
                    }
                    else if (m_Detector < close)
                    {
                        if (m_HoldLeft > 0)
                            --m_HoldLeft;
                        else
                            m_Open = false;
                    }
                    const float target = m_Open ? 1.0f : floor;
                    const float coefficient = target > m_Gain ? attack : release;
                    m_Gain = target + (m_Gain - target) * coefficient;
                    lowest = std::min(lowest, m_Gain);
                    left[n] *= m_Gain;
                    right[n] *= m_Gain;
                }
                m_GainReduction.store(-LinearToDb(lowest), std::memory_order_relaxed);
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
            }
            void Reset() override
            {
                m_Detector = 0.0f;
                m_Gain = 0.0f;
                m_Open = false;
                m_HoldLeft = 0;
            }

        private:
            float m_Detector = 0.0f;
            float m_Gain = 0.0f;
            bool m_Open = false;
            uint32_t m_HoldLeft = 0;
        };

        class DelayEffect final : public AudioEffect
        {
            enum { Mode, TimeLeft, TimeRight, Feedback, Damping, Wet, Dry };

        public:
            explicit DelayEffect(float sampleRate) : AudioEffect(AudioEffectType::Delay, sampleRate)
            {
                const uint32_t frames = static_cast<uint32_t>(2.0f * sampleRate) + 8;
                m_Lines[0].Resize(frames);
                m_Lines[1].Resize(frames);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const int mode = std::clamp(static_cast<int>(Value(Mode)), 0, 2);
                const float targetL = std::clamp(Value(TimeLeft), 1.0f, 2000.0f) * 0.001f * m_SampleRate;
                const float targetR = std::clamp(Value(TimeRight), 1.0f, 2000.0f) * 0.001f * m_SampleRate;
                if (!m_Started)
                {
                    m_TimeL = targetL;
                    m_TimeR = targetR;
                    m_Started = true;
                }
                const float slew = 1.0f - SmoothingCoefficient(0.05f, m_SampleRate);
                m_Damp[0].Set(Value(Damping), m_SampleRate);
                m_Damp[1].G = m_Damp[0].G;
                float feedback, wet, dry;
                const float feedbackStep = m_Feedback.BeginLinear(std::clamp(Value(Feedback), 0.0f, 0.95f), feedback, frames);
                const float wetStep = m_Wet.Begin(Value(Wet), wet, frames);
                const float dryStep = m_Dry.Begin(Value(Dry), dry, frames);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    feedback += feedbackStep;
                    wet += wetStep;
                    dry += dryStep;
                    m_TimeL += (targetL - m_TimeL) * slew;
                    m_TimeR += (targetR - m_TimeR) * slew;
                    const float echoL = m_Lines[0].Read(m_TimeL);
                    const float echoR = m_Lines[1].Read(m_TimeR);
                    const float backL = m_Damp[0].Process(echoL) * feedback;
                    const float backR = m_Damp[1].Process(echoR) * feedback;
                    const float inL = left[n], inR = right[n];
                    switch (mode)
                    {
                    case 0: m_Lines[0].Push(inL + backL); m_Lines[1].Push(inR + backR); break;
                    case 1: m_Lines[0].Push(0.5f * (inL + inR) + backR); m_Lines[1].Push(backL); break;
                    default: m_Lines[0].Push(inL + backR); m_Lines[1].Push(inR + backL); break;
                    }
                    left[n] = inL * dry + echoL * wet;
                    right[n] = inR * dry + echoR * wet;
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Started = false;
                m_TimeL = m_TimeR = 0.0f;
                m_Damp[0] = {};
                m_Damp[1] = {};
                m_Feedback = {};
                m_Wet = {};
                m_Dry = {};
            }
            void Reset() override
            {
                m_Lines[0].Reset();
                m_Lines[1].Reset();
                m_Damp[0].Reset();
                m_Damp[1].Reset();
            }

        private:
            DelayLine m_Lines[2];
            OnePoleLowPass m_Damp[2];
            float m_TimeL = 0.0f, m_TimeR = 0.0f;
            bool m_Started = false;
            GainRamp m_Feedback, m_Wet, m_Dry;
        };

        class ReverbEffect final : public AudioEffect
        {
            enum { PreDelay, DecayTime, HFRatio, RoomSize, Diffusion, EarlyLevel, Width, Wet, Dry };
            static constexpr uint32_t kLines = 8;
            static constexpr uint32_t kDiffusers = 4;
            static constexpr uint32_t kTaps = 8;
            static constexpr float kLineMs[kLines] = { 29.7f, 37.1f, 41.1f, 43.7f, 53.5f, 59.3f, 67.1f, 73.3f };
            static constexpr float kModulationHz[kLines] = { 0.31f, 0.47f, 0.59f, 0.71f, 0.83f, 0.97f, 1.09f, 1.23f };
            static constexpr float kDiffuserMs[2][kDiffusers] = { { 4.77f, 3.59f, 12.73f, 9.31f }, { 4.93f, 3.71f, 12.29f, 9.67f } };
            static constexpr float kTapMs[2][kTaps] = { { 3.1f, 7.9f, 11.3f, 17.7f, 23.1f, 29.9f, 37.3f, 43.9f }, { 4.3f, 8.9f, 13.1f, 16.3f, 24.7f, 31.1f, 35.9f, 45.1f } };
            static constexpr float kTapGain[kTaps] = { 0.84f, 0.72f, 0.60f, 0.52f, 0.43f, 0.36f, 0.30f, 0.25f };
            static constexpr float kMaxScale = 2.0f;
            static constexpr float kModulationMs = 0.3f;
            static constexpr float kHighReferenceHz = 5000.0f;

            static float Scale(float roomSize) { return 0.4f + 1.6f * std::clamp(roomSize, 0.0f, 1.0f); }

        public:
            explicit ReverbEffect(float sampleRate) : AudioEffect(AudioEffectType::Reverb, sampleRate)
            {
                const float msToFrames = sampleRate * 0.001f;
                for (uint32_t c = 0; c < 2; ++c)
                {
                    m_PreDelay[c].Resize(static_cast<uint32_t>((200.0f + 46.0f * kMaxScale) * msToFrames) + 8);
                    for (uint32_t d = 0; d < kDiffusers; ++d)
                    {
                        m_DiffuserLength[c][d] = std::max<uint32_t>(1, static_cast<uint32_t>(kDiffuserMs[c][d] * msToFrames));
                        m_Diffusers[c][d].Resize(m_DiffuserLength[c][d] + 1);
                    }
                }
                for (uint32_t i = 0; i < kLines; ++i)
                {
                    m_Lines[i].Resize(static_cast<uint32_t>((kLineMs[i] * kMaxScale + 2.0f * kModulationMs) * msToFrames) + 8);
                    const float phase = kTwoPi * static_cast<float>(i) / static_cast<float>(kLines);
                    m_Phasor[i] = { std::cos(phase), std::sin(phase) };
                    const float w = kTwoPi * kModulationHz[i] / sampleRate;
                    m_Rotation[i] = { std::cos(w), std::sin(w) };
                }
                m_TapNorm = 0.0f;
                for (float gain : kTapGain)
                    m_TapNorm += gain * gain;
                m_TapNorm = 1.0f / std::sqrt(m_TapNorm);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float msToFrames = m_SampleRate * 0.001f;
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                if (!m_Started)
                {
                    m_Scale = Scale(Value(RoomSize));
                    m_PreDelayFrames = std::clamp(Value(PreDelay), 0.0f, 200.0f) * msToFrames;
                }
                m_Started = true;
                SmoothTowards(m_Scale, Scale(Value(RoomSize)), k, false);
                SmoothTowards(m_PreDelayFrames, std::clamp(Value(PreDelay), 0.0f, 200.0f) * msToFrames, k, false);
                const float decay = std::max(Value(DecayTime), 0.05f);
                const float decayHigh = decay * std::clamp(Value(HFRatio), 0.05f, 1.0f);
                const float diffusion = 0.7f * std::clamp(Value(Diffusion), 0.0f, 1.0f);
                const float width = std::clamp(Value(Width), 0.0f, 1.0f);

                const float cosine = std::cos(kTwoPi * std::min(kHighReferenceHz, 0.45f * m_SampleRate) / m_SampleRate);
                float lengths[kLines];
                float meanSquareGain = 0.0f;
                for (uint32_t i = 0; i < kLines; ++i)
                {
                    lengths[i] = kLineMs[i] * m_Scale * msToFrames;
                    const float low = std::pow(10.0f, -3.0f * lengths[i] / (decay * m_SampleRate));
                    const float high = std::pow(10.0f, -3.0f * lengths[i] / (decayHigh * m_SampleRate));
                    const float r = (high * high) / (low * low);
                    float a1 = 0.0f;
                    if (r < 0.9999f)
                    {
                        const float b = 1.0f - r * cosine;
                        a1 = (b - std::sqrt(std::max(b * b - (1.0f - r) * (1.0f - r), 0.0f))) / (1.0f - r);
                    }
                    m_A1[i] = a1;
                    m_B0[i] = low * (1.0f - a1);
                    meanSquareGain += low * low;
                }
                meanSquareGain /= static_cast<float>(kLines);
                const float inputGain = std::sqrt(std::max(1.0f - meanSquareGain, 1e-4f));
                const float modulation = kModulationMs * msToFrames;

                float wet, dry, early;
                const float wetStep = m_Wet.Begin(Value(Wet), wet, frames);
                const float dryStep = m_Dry.Begin(Value(Dry), dry, frames);
                const float earlyStep = m_Early.Begin(Value(EarlyLevel), early, frames);
                float tapFrames[2][kTaps];
                for (uint32_t c = 0; c < 2; ++c)
                    for (uint32_t t = 0; t < kTaps; ++t)
                        tapFrames[c][t] = m_PreDelayFrames + kTapMs[c][t] * m_Scale * msToFrames;

                for (uint32_t n = 0; n < frames; ++n)
                {
                    wet += wetStep;
                    dry += dryStep;
                    early += earlyStep;
                    const float inL = left[n], inR = right[n];
                    m_PreDelay[0].Push(inL);
                    m_PreDelay[1].Push(inR);

                    float earlyOut[2] = { 0.0f, 0.0f };
                    for (uint32_t c = 0; c < 2; ++c)
                        for (uint32_t t = 0; t < kTaps; ++t)
                            earlyOut[c] += m_PreDelay[c].Read(tapFrames[c][t]) * kTapGain[t];

                    float diffused[2];
                    for (uint32_t c = 0; c < 2; ++c)
                    {
                        float x = m_PreDelay[c].Read(std::max(m_PreDelayFrames, 1.0f));
                        for (uint32_t d = 0; d < kDiffusers; ++d)
                        {
                            const float delayed = m_Diffusers[c][d].Tap(m_DiffuserLength[c][d]);
                            const float v = x + diffusion * delayed;
                            m_Diffusers[c][d].Push(v);
                            x = delayed - diffusion * v;
                        }
                        diffused[c] = x * inputGain;
                    }

                    float y[kLines];
                    float sum = 0.0f;
                    for (uint32_t i = 0; i < kLines; ++i)
                    {
                        const float delay = lengths[i] + modulation * (1.0f + m_Phasor[i].imag());
                        const float x = m_Lines[i].Read(delay);
                        m_Filter[i] = m_B0[i] * x + m_A1[i] * m_Filter[i];
                        y[i] = m_Filter[i];
                        sum += y[i];
                        m_Phasor[i] *= m_Rotation[i];
                    }
                    const float householder = sum * (2.0f / static_cast<float>(kLines));
                    float outL = 0.0f, outR = 0.0f;
                    for (uint32_t i = 0; i < kLines; ++i)
                    {
                        const float injected = (i & 1u) ? diffused[1] : diffused[0];
                        const float sign = (i & 2u) ? -1.0f : 1.0f;
                        m_Lines[i].Push(y[i] - householder + sign * injected);
                        outL += (i & 1u) ? -y[i] : y[i];
                        outR += (i & 2u) ? -y[i] : y[i];
                    }
                    outL *= 0.5f;
                    outR *= 0.5f;
                    float l = outL + earlyOut[0] * m_TapNorm * early;
                    float r = outR + earlyOut[1] * m_TapNorm * early;
                    const float mid = 0.5f * (l + r);
                    const float side = 0.5f * (l - r) * width;
                    l = mid + side;
                    r = mid - side;
                    left[n] = inL * dry + l * wet;
                    right[n] = inR * dry + r * wet;
                }
                for (Complex& phasor : m_Phasor)
                    phasor /= std::abs(phasor);
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                for (uint32_t i = 0; i < kLines; ++i)
                {
                    const float phase = kTwoPi * static_cast<float>(i) / static_cast<float>(kLines);
                    m_Phasor[i] = { std::cos(phase), std::sin(phase) };
                }
                m_Scale = 1.0f;
                m_PreDelayFrames = 0.0f;
                m_Started = false;
                m_Wet = {};
                m_Dry = {};
                m_Early = {};
            }
            void Reset() override
            {
                for (uint32_t c = 0; c < 2; ++c)
                {
                    m_PreDelay[c].Reset();
                    for (DelayLine& diffuser : m_Diffusers[c])
                        diffuser.Reset();
                }
                for (uint32_t i = 0; i < kLines; ++i)
                {
                    m_Lines[i].Reset();
                    m_Filter[i] = 0.0f;
                }
            }

        private:
            DelayLine m_PreDelay[2];
            DelayLine m_Diffusers[2][kDiffusers];
            uint32_t m_DiffuserLength[2][kDiffusers] = {};
            DelayLine m_Lines[kLines];
            float m_Filter[kLines] = {};
            float m_B0[kLines] = {};
            float m_A1[kLines] = {};
            Complex m_Phasor[kLines];
            Complex m_Rotation[kLines];
            float m_TapNorm = 1.0f;
            float m_Scale = 1.0f;
            float m_PreDelayFrames = 0.0f;
            bool m_Started = false;
            GainRamp m_Wet, m_Dry, m_Early;
        };

        std::vector<std::vector<float>> PrepareImpulse(const AudioClip& clip, float sampleRate, float maxSeconds)
        {
            std::vector<float> interleaved;
            const uint32_t channels = std::max<uint32_t>(clip.GetChannels(), 1);
            if (clip.IsDecoded())
                interleaved = clip.GetSamples();
            else
            {
                AudioClipDecoder decoder;
                if (!decoder.Open(Ref<AudioClip>(const_cast<AudioClip*>(&clip))))
                    return {};
                interleaved.resize(static_cast<size_t>(clip.GetFrameCount()) * channels);
                const uint64_t read = decoder.Read(interleaved.data(), clip.GetFrameCount());
                interleaved.resize(static_cast<size_t>(read) * channels);
            }
            const uint64_t sourceFrames = interleaved.size() / channels;
            const uint32_t used = std::min<uint32_t>(channels, 2);
            const double ratio = static_cast<double>(clip.GetSampleRate()) / static_cast<double>(sampleRate);
            uint64_t outFrames = static_cast<uint64_t>(std::floor(static_cast<double>(sourceFrames) / ratio));
            const uint64_t limit = static_cast<uint64_t>(maxSeconds * sampleRate);
            if (outFrames > limit)
            {
                NOXAUDIO_WARN("Audio: the impulse response {} is longer than {:.0f} s; the rest is not used", clip.GetPath().generic_string(), maxSeconds);
                outFrames = limit;
            }
            std::vector<std::vector<float>> result(used, std::vector<float>(outFrames, 0.0f));
            if (std::fabs(ratio - 1.0) < 1e-9)
            {
                for (uint32_t c = 0; c < used; ++c)
                    for (uint64_t i = 0; i < outFrames; ++i)
                        result[c][i] = interleaved[i * channels + c];
                return result;
            }
            constexpr int kHalfWidth = 16;
            const double cutoff = std::min(1.0, 1.0 / ratio);
            for (uint64_t i = 0; i < outFrames; ++i)
            {
                const double position = static_cast<double>(i) * ratio;
                const int64_t centre = static_cast<int64_t>(std::floor(position));
                for (uint32_t c = 0; c < used; ++c)
                {
                    double sum = 0.0;
                    for (int64_t k = centre - kHalfWidth + 1; k <= centre + kHalfWidth; ++k)
                    {
                        if (k < 0 || k >= static_cast<int64_t>(sourceFrames))
                            continue;
                        const double x = position - static_cast<double>(k);
                        const double t = x * cutoff;
                        const double sinc = std::fabs(t) < 1e-9 ? 1.0 : std::sin(3.14159265358979323846 * t) / (3.14159265358979323846 * t);
                        const double window = 0.5 + 0.5 * std::cos(3.14159265358979323846 * x / kHalfWidth);
                        sum += interleaved[static_cast<size_t>(k) * channels + c] * sinc * window * cutoff;
                    }
                    result[c][i] = static_cast<float>(sum);
                }
            }
            return result;
        }

        class ConvolutionEffect final : public AudioEffect
        {
            enum { PreDelay, Wet, Dry, Normalize };
            static constexpr uint32_t kPartition = kMax;
            static constexpr uint32_t kSize = 2 * kPartition;
            static constexpr uint32_t kBins = kPartition + 1;

        public:
            ConvolutionEffect(float sampleRate, const AudioClip* impulse) : AudioEffect(AudioEffectType::ConvolutionReverb, sampleRate)
            {
                m_Fft.Init(kSize);
                m_PreDelay[0].Resize(static_cast<uint32_t>(0.2f * sampleRate) + 8);
                m_PreDelay[1].Resize(static_cast<uint32_t>(0.2f * sampleRate) + 8);
                m_Work.resize(kSize);
                m_History[0].assign(kSize, 0.0f);
                m_History[1].assign(kSize, 0.0f);
                if (!impulse || impulse->GetFrameCount() == 0)
                    return;
                const std::vector<std::vector<float>> channels = PrepareImpulse(*impulse, sampleRate, 10.0f);
                if (channels.empty() || channels[0].empty())
                    return;
                const size_t frames = channels[0].size();
                m_Partitions = static_cast<uint32_t>((frames + kPartition - 1) / kPartition);
                double energy = 0.0;
                for (const std::vector<float>& channel : channels)
                {
                    double e = 0.0;
                    for (float x : channel)
                        e += static_cast<double>(x) * x;
                    energy = std::max(energy, e);
                }
                m_NormalizeGain = energy > 0.0 ? static_cast<float>(1.0 / std::sqrt(energy)) : 1.0f;
                m_Impulse.assign(static_cast<size_t>(m_Partitions) * kBins * 2, Complex());
                for (uint32_t c = 0; c < 2; ++c)
                {
                    const std::vector<float>& source = channels[std::min<size_t>(c, channels.size() - 1)];
                    for (uint32_t p = 0; p < m_Partitions; ++p)
                    {
                        std::fill(m_Work.begin(), m_Work.end(), Complex());
                        for (uint32_t i = 0; i < kPartition; ++i)
                        {
                            const size_t index = static_cast<size_t>(p) * kPartition + i;
                            if (index < frames)
                                m_Work[i] = source[index];
                        }
                        m_Fft.Forward(m_Work.data());
                        std::copy(m_Work.begin(), m_Work.begin() + kBins, m_Impulse.begin() + Offset(p, c));
                    }
                }
                m_Spectra.assign(static_cast<size_t>(m_Partitions) * kBins * 2, Complex());
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                float wet, dry;
                const float normalize = Value(Normalize) >= 0.5f ? m_NormalizeGain : 1.0f;
                const float wetStep = m_Wet.BeginLinear(DbToGain(Value(Wet)) * normalize, wet, frames);
                const float dryStep = m_Dry.Begin(Value(Dry), dry, frames);
                if (m_Partitions == 0 || frames != kPartition)
                {
                    for (uint32_t n = 0; n < frames; ++n)
                    {
                        dry += dryStep;
                        left[n] *= dry;
                        right[n] *= dry;
                    }
                    return;
                }
                const float preDelay = std::max(std::clamp(Value(PreDelay), 0.0f, 200.0f) * 0.001f * m_SampleRate, 0.0f);
                const uint32_t preDelayFrames = static_cast<uint32_t>(preDelay);

                for (uint32_t c = 0; c < 2; ++c)
                    std::memmove(m_History[c].data(), m_History[c].data() + kPartition, sizeof(float) * kPartition);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    m_PreDelay[0].Push(left[n]);
                    m_PreDelay[1].Push(right[n]);
                    m_History[0][kPartition + n] = preDelayFrames == 0 ? left[n] : m_PreDelay[0].Tap(preDelayFrames + 1);
                    m_History[1][kPartition + n] = preDelayFrames == 0 ? right[n] : m_PreDelay[1].Tap(preDelayFrames + 1);
                }
                for (uint32_t i = 0; i < kSize; ++i)
                    m_Work[i] = { m_History[0][i], m_History[1][i] };
                m_Fft.Forward(m_Work.data());

                m_Head = (m_Head + m_Partitions - 1) % m_Partitions;
                Complex* newestL = m_Spectra.data() + Offset(m_Head, 0);
                Complex* newestR = m_Spectra.data() + Offset(m_Head, 1);
                for (uint32_t k = 0; k < kBins; ++k)
                {
                    const Complex z = m_Work[k];
                    const Complex mirror = std::conj(m_Work[(kSize - k) % kSize]);
                    newestL[k] = 0.5f * (z + mirror);
                    newestR[k] = Complex(0.0f, -0.5f) * (z - mirror);
                }

                std::array<Complex, kBins> sumL{}, sumR{};
                for (uint32_t p = 0; p < m_Partitions; ++p)
                {
                    const uint32_t slot = (m_Head + p) % m_Partitions;
                    const Complex* xl = m_Spectra.data() + Offset(slot, 0);
                    const Complex* xr = m_Spectra.data() + Offset(slot, 1);
                    const Complex* hl = m_Impulse.data() + Offset(p, 0);
                    const Complex* hr = m_Impulse.data() + Offset(p, 1);
                    for (uint32_t k = 0; k < kBins; ++k)
                    {
                        sumL[k] += xl[k] * hl[k];
                        sumR[k] += xr[k] * hr[k];
                    }
                }
                for (uint32_t k = 0; k < kBins; ++k)
                    m_Work[k] = sumL[k] + Complex(0.0f, 1.0f) * sumR[k];
                for (uint32_t k = kBins; k < kSize; ++k)
                    m_Work[k] = std::conj(sumL[kSize - k]) + Complex(0.0f, 1.0f) * std::conj(sumR[kSize - k]);
                m_Fft.Inverse(m_Work.data());
                const float scale = 1.0f / static_cast<float>(kSize);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    wet += wetStep;
                    dry += dryStep;
                    const Complex y = m_Work[kPartition + n] * scale;
                    left[n] = left[n] * dry + y.real() * wet;
                    right[n] = right[n] * dry + y.imag() * wet;
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Head = 0;
                m_Wet = {};
                m_Dry = {};
            }
            void Reset() override
            {
                std::fill(m_Spectra.begin(), m_Spectra.end(), Complex());
                std::fill(m_History[0].begin(), m_History[0].end(), 0.0f);
                std::fill(m_History[1].begin(), m_History[1].end(), 0.0f);
                m_PreDelay[0].Reset();
                m_PreDelay[1].Reset();
            }

        private:
            size_t Offset(uint32_t partition, uint32_t channel) const { return (static_cast<size_t>(partition) * 2 + channel) * kBins; }

            FFT m_Fft;
            uint32_t m_Partitions = 0;
            uint32_t m_Head = 0;
            float m_NormalizeGain = 1.0f;
            std::vector<Complex> m_Impulse;
            std::vector<Complex> m_Spectra;
            std::vector<Complex> m_Work;
            std::vector<float> m_History[2];
            DelayLine m_PreDelay[2];
            GainRamp m_Wet, m_Dry;
        };

        class ModulatedDelayEffect final : public AudioEffect
        {
            enum { Rate, Depth, Delay, Feedback, Spread, Mix };

        public:
            ModulatedDelayEffect(AudioEffectType type, float sampleRate) : AudioEffect(type, sampleRate)
            {
                m_Voices = type == AudioEffectType::Chorus ? 3u : 1u;
                const float maxMs = type == AudioEffectType::Chorus ? 60.0f : 20.0f;
                m_Lines[0].Resize(static_cast<uint32_t>(maxMs * 0.001f * sampleRate) + 8);
                m_Lines[1].Resize(static_cast<uint32_t>(maxMs * 0.001f * sampleRate) + 8);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float msToFrames = 0.001f * m_SampleRate;
                const float depth = std::max(Value(Depth), 0.0f) * msToFrames;
                const float base = std::max(Value(Delay), 0.05f) * msToFrames;
                const float increment = std::max(Value(Rate), 0.0f) / m_SampleRate;
                const float spread = std::clamp(Value(Spread), 0.0f, 1.0f) * 0.25f;
                float feedback, mix;
                const float feedbackStep = m_Feedback.BeginLinear(std::clamp(Value(Feedback), -0.95f, 0.95f), feedback, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                const float voiceGain = 1.0f / static_cast<float>(m_Voices);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    feedback += feedbackStep;
                    mix += mixStep;
                    float* io[2] = { &left[n], &right[n] };
                    for (uint32_t c = 0; c < 2; ++c)
                    {
                        float wet = 0.0f;
                        for (uint32_t v = 0; v < m_Voices; ++v)
                        {
                            float phase = m_Phase + (c == 1 ? spread : 0.0f) + static_cast<float>(v) / static_cast<float>(m_Voices);
                            phase -= std::floor(phase);
                            const float lfo = 0.5f + 0.5f * std::sin(kTwoPi * phase);
                            wet += m_Lines[c].Read(base + depth * lfo);
                        }
                        wet *= voiceGain;
                        const float dry = *io[c];
                        m_Lines[c].Push(dry + wet * feedback);
                        *io[c] = dry * (1.0f - mix) + wet * mix;
                    }
                    m_Phase += increment;
                    m_Phase -= std::floor(m_Phase);
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Phase = 0.0f;
                m_Feedback = {};
                m_Mix = {};
            }
            void Reset() override
            {
                m_Lines[0].Reset();
                m_Lines[1].Reset();
            }

        private:
            DelayLine m_Lines[2];
            uint32_t m_Voices = 1;
            float m_Phase = 0.0f;
            GainRamp m_Feedback, m_Mix;
        };

        class PhaserEffect final : public AudioEffect
        {
            enum { Rate, Depth, Frequency, Feedback, Stages, Spread, Mix };
            static constexpr uint32_t kMaxStages = 12;
            static constexpr float kRangeOctaves = 2.0f;

        public:
            explicit PhaserEffect(float sampleRate) : AudioEffect(AudioEffectType::Phaser, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                static constexpr uint32_t kStageCounts[] = { 2, 4, 6, 8, 12 };
                const uint32_t stages = kStageCounts[std::clamp(static_cast<int>(Value(Stages)), 0, 4)];
                const float increment = std::max(Value(Rate), 0.0f) / m_SampleRate;
                const float centre = std::clamp(Value(Frequency), 20.0f, m_SampleRate * 0.45f);
                const float depth = std::clamp(Value(Depth), 0.0f, 1.0f) * kRangeOctaves;
                const float spread = std::clamp(Value(Spread), 0.0f, 1.0f) * 0.25f;
                float feedback, mix;
                const float feedbackStep = m_Feedback.BeginLinear(std::clamp(Value(Feedback), -0.95f, 0.95f), feedback, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                float coefficient[2] = {};
                for (uint32_t n = 0; n < frames; ++n)
                {
                    feedback += feedbackStep;
                    mix += mixStep;
                    if ((n & 7u) == 0)
                    {
                        for (uint32_t c = 0; c < 2; ++c)
                        {
                            float phase = m_Phase + (c == 1 ? spread : 0.0f);
                            phase -= std::floor(phase);
                            const float frequency = std::min(centre * std::exp2(depth * std::sin(kTwoPi * phase)), m_SampleRate * 0.45f);
                            const float t = std::tan(kPi * frequency / m_SampleRate);
                            coefficient[c] = (t - 1.0f) / (t + 1.0f);
                        }
                    }
                    float* io[2] = { &left[n], &right[n] };
                    for (uint32_t c = 0; c < 2; ++c)
                    {
                        float x = *io[c] + m_Last[c] * feedback;
                        for (uint32_t s = 0; s < stages; ++s)
                        {
                            const float y = coefficient[c] * x + m_State[c][s];
                            m_State[c][s] = x - coefficient[c] * y;
                            x = y;
                        }
                        m_Last[c] = x;
                        *io[c] = *io[c] * (1.0f - mix) + x * mix;
                    }
                    m_Phase += increment;
                    m_Phase -= std::floor(m_Phase);
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Phase = 0.0f;
                m_Feedback = {};
                m_Mix = {};
            }
            void Reset() override
            {
                std::memset(m_State, 0, sizeof(m_State));
                m_Last[0] = m_Last[1] = 0.0f;
            }

        private:
            float m_State[2][kMaxStages] = {};
            float m_Last[2] = {};
            float m_Phase = 0.0f;
            GainRamp m_Feedback, m_Mix;
        };

        struct HalfBand
        {
            static constexpr int kTaps = 31;
            static constexpr int kCentre = kTaps / 2;
            float H[kTaps] = {};
            HalfBand()
            {
                auto bessel = [](double x)
                {
                    double sum = 1.0, term = 1.0;
                    for (int k = 1; k < 30; ++k)
                    {
                        term *= (x / (2.0 * k)) * (x / (2.0 * k));
                        sum += term;
                    }
                    return sum;
                };
                const double beta = 8.0;
                for (int i = 0; i < kTaps; ++i)
                {
                    const int m = i - kCentre;
                    const double sinc = m == 0 ? 0.5 : std::sin(3.14159265358979323846 * m / 2.0) / (3.14159265358979323846 * m);
                    const double r = static_cast<double>(m) / kCentre;
                    const double window = bessel(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel(beta);
                    H[i] = static_cast<float>(sinc * window);
                }
            }
        };
        const HalfBand& HalfBandFilter()
        {
            static const HalfBand filter;
            return filter;
        }

        class DistortionEffect final : public AudioEffect
        {
            enum { Type, Drive, Tone, Output, Mix };

        public:
            explicit DistortionEffect(float sampleRate) : AudioEffect(AudioEffectType::Distortion, sampleRate)
            {
                m_Dc[0].Prepare(sampleRate);
                m_Dc[1].Prepare(sampleRate);
            }

            static float Shape(int type, float x)
            {
                switch (type)
                {
                case 0: return std::tanh(x);
                case 1: return std::clamp(x, -1.0f, 1.0f);
                case 2: return std::sin(x);
                default: return std::tanh(x + 0.3f) - 0.29131261f;
                }
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const HalfBand& filter = HalfBandFilter();
                const int type = std::clamp(static_cast<int>(Value(Type)), 0, 3);
                float tone, toneTo;
                m_Tone.Begin(Value(Tone), m_SampleRate, tone, toneTo);
                float drive, output, mix;
                const float driveStep = m_Drive.Begin(std::max(Value(Drive), 0.0f), drive, frames);
                const float outputStep = m_Output.Begin(Value(Output), output, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                for (uint32_t c = 0; c < 2; ++c)
                {
                    float* io = c == 0 ? left : right;
                    float d = drive, o = output, m = mix;
                    for (uint32_t start = 0; start < frames; start += kCoefficientStep)
                    {
                        const uint32_t end = std::min(frames, start + kCoefficientStep);
                        m_ToneFilter[c].Set(BiquadType::LowPass, FrequencyRamp::At(tone, toneTo, static_cast<float>(end) / static_cast<float>(frames)), 0.707f, 0.0f, m_SampleRate);
                        for (uint32_t n = start; n < end; ++n)
                        {
                            d += driveStep;
                            o += outputStep;
                            m += mixStep;
                            const float dry = io[n];
                            m_Up[c][m_UpPosition[c]] = dry;
                            float shaped[2];
                            for (int phase = 0; phase < 2; ++phase)
                            {
                                float u = 0.0f;
                                for (int k = phase; k < HalfBand::kTaps; k += 2)
                                    u += filter.H[k] * m_Up[c][(m_UpPosition[c] + kUpSize - (k - phase) / 2) % kUpSize];
                                shaped[phase] = Shape(type, 2.0f * u * d);
                            }
                            m_UpPosition[c] = (m_UpPosition[c] + 1) % kUpSize;
                            for (int phase = 0; phase < 2; ++phase)
                            {
                                m_Down[c][m_DownPosition[c]] = shaped[phase];
                                m_DownPosition[c] = (m_DownPosition[c] + 1) % HalfBand::kTaps;
                            }
                            float y = 0.0f;
                            for (int k = 0; k < HalfBand::kTaps; ++k)
                                y += filter.H[k] * m_Down[c][(m_DownPosition[c] + HalfBand::kTaps - 1 - k) % HalfBand::kTaps];
                            y = m_ToneFilter[c].Process(m_Dc[c].Process(y)) * o;
                            io[n] = dry * (1.0f - m) + y * m;
                        }
                    }
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_UpPosition[0] = m_UpPosition[1] = 0;
                m_DownPosition[0] = m_DownPosition[1] = 0;
                m_ToneFilter[0] = {};
                m_ToneFilter[1] = {};
                m_Tone = {};
                m_Drive = {};
                m_Output = {};
                m_Mix = {};
            }
            void Reset() override
            {
                std::memset(m_Up, 0, sizeof(m_Up));
                std::memset(m_Down, 0, sizeof(m_Down));
                for (uint32_t c = 0; c < 2; ++c)
                {
                    m_Dc[c].Reset();
                    m_ToneFilter[c].Reset();
                }
            }

        private:
            static constexpr int kUpSize = HalfBand::kTaps / 2 + 1;
            float m_Up[2][kUpSize] = {};
            int m_UpPosition[2] = {};
            float m_Down[2][HalfBand::kTaps] = {};
            int m_DownPosition[2] = {};
            DcBlocker m_Dc[2];
            Biquad m_ToneFilter[2];
            FrequencyRamp m_Tone;
            GainRamp m_Drive, m_Output, m_Mix;
        };

        class BitcrusherEffect final : public AudioEffect
        {
            enum { Bits, SampleRate, Mix };

        public:
            explicit BitcrusherEffect(float sampleRate) : AudioEffect(AudioEffectType::Bitcrusher, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float levels = std::exp2(std::clamp(Value(Bits), 1.0f, 24.0f) - 1.0f);
                const float increment = std::clamp(Value(SampleRate), 1.0f, m_SampleRate) / m_SampleRate;
                float mix;
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    mix += mixStep;
                    if (m_Phase >= 1.0f)
                    {
                        m_Phase -= std::floor(m_Phase);
                        m_Held[0] = std::round(left[n] * levels) / levels;
                        m_Held[1] = std::round(right[n] * levels) / levels;
                    }
                    m_Phase += increment;
                    left[n] = left[n] * (1.0f - mix) + m_Held[0] * mix;
                    right[n] = right[n] * (1.0f - mix) + m_Held[1] * mix;
                }
            }
            // As constructed (parameters kept): Reset, and the parameter smoothing and LFO phases too.
            void Restart() override
            {
                Reset();
                m_Mix = {};
            }
            void Reset() override
            {
                m_Phase = 1.0f;
                m_Held[0] = m_Held[1] = 0.0f;
            }

        private:
            float m_Phase = 1.0f;
            float m_Held[2] = {};
            GainRamp m_Mix;
        };

        class AutoPanEffect final : public AudioEffect
        {
            enum { Rate, Depth, Phase };

        public:
            explicit AutoPanEffect(float sampleRate) : AudioEffect(AudioEffectType::AutoPan, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const double step = std::max(Value(Rate), 0.0f) / m_SampleRate;
                float depth;
                const float depthStep = m_Depth.BeginLinear(std::clamp(Value(Depth), 0.0f, 1.0f), depth, frames);
                for (uint32_t n = 0; n < frames; ++n)
                {
                    depth += depthStep;
                    constexpr float kQuarter = 1.57079632679f;
                    const float pan = depth * std::sin(4.0f * kQuarter * static_cast<float>(m_Position + Value(Phase)));
                    const float mono = 0.5f * (left[n] + right[n]);
                    const float angle = (pan + 1.0f) * 0.5f * kQuarter; // equal power
                    left[n] = mono * std::cos(angle);
                    right[n] = mono * std::sin(angle);
                    m_Position += step;
                    m_Position -= std::floor(m_Position);
                }
            }
            void Restart() override
            {
                Reset();
                m_Position = 0.0;
                m_Depth = {};
            }
            void Reset() override {}

        private:
            double m_Position = 0.0;
            GainRamp m_Depth;
        };

        class ButterEffect final : public AudioEffect
        {
            enum { Warmth, Glue, Tone, Mix, Output };

        public:
            explicit ButterEffect(float sampleRate) : AudioEffect(AudioEffectType::Butter, sampleRate)
            {
                m_Dc[0].Prepare(sampleRate);
                m_Dc[1].Prepare(sampleRate);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float warmth = std::clamp(Value(Warmth), 0.0f, 1.0f);
                const float glue = std::clamp(Value(Glue), 0.0f, 1.0f);
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                bool bodyChanged = !m_Started;
                bodyChanged |= SmoothTowards(m_Warmth, warmth, k, false);
                SmoothTowards(m_ToneHz, std::clamp(Value(Tone), 800.0f, std::min(16000.0f, m_SampleRate * 0.45f)), k, true);
                m_Started = true;

                if (bodyChanged)
                {
                    const float bodyDb = m_Warmth * 2.4f;
                    m_Body[0].Set(BiquadType::LowShelf, 145.0f, 0.707f, bodyDb, m_SampleRate);
                    m_Body[1].B0 = m_Body[0].B0; m_Body[1].B1 = m_Body[0].B1; m_Body[1].B2 = m_Body[0].B2;
                    m_Body[1].A1 = m_Body[0].A1; m_Body[1].A2 = m_Body[0].A2;
                }
                m_ToneFilter[0].Set(m_ToneHz, m_SampleRate);
                m_ToneFilter[1].G = m_ToneFilter[0].G;

                const float preDrive = 1.0f + m_Warmth * 3.6f;
                const float bias = m_Warmth * 0.16f;
                const float dcBias = std::tanh(bias);
                const float satNorm = 1.0f / std::max(0.55f, std::tanh(preDrive));

                const float threshold = -22.0f * glue;
                const float ratio = 1.0f + 3.5f * glue;
                constexpr float kKnee = 12.0f;
                const float attack = SmoothingCoefficient(0.012f, m_SampleRate);
                const float release = SmoothingCoefficient(0.14f, m_SampleRate);
                const float rmsCoeff = SmoothingCoefficient(0.015f, m_SampleRate);
                const float autoMakeup = DbToLinear(glue * 5.2f);

                float mix, output;
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                const float outStep = m_Output.Begin(Value(Output), output, frames);

                float deepest = 0.0f;
                for (uint32_t n = 0; n < frames; ++n)
                {
                    mix += mixStep;
                    output += outStep;
                    const float dryL = left[n];
                    const float dryR = right[n];

                    // Warm body low-shelf + asymmetric tape saturation (2nd & 3rd harmonics) + DC block.
                    float l = m_Body[0].Process(dryL);
                    float r = m_Body[1].Process(dryR);
                    if (m_Warmth > 1e-4f)
                    {
                        l = m_Dc[0].Process((std::tanh(l * preDrive + bias) - dcBias) * satNorm);
                        r = m_Dc[1].Process((std::tanh(r * preDrive + bias) - dcBias) * satNorm);
                    }

                    // Smooth RMS soft-knee glue compression with automatic makeup gain.
                    if (glue > 1e-4f)
                    {
                        const float peak = std::max(std::fabs(l), std::fabs(r));
                        m_Power = rmsCoeff * m_Power + (1.0f - rmsCoeff) * peak * peak;
                        const float x = LinearToDb(std::sqrt(m_Power));
                        const float reduction = CompressorEffect::GainComputer(x, threshold, ratio, kKnee) - x;
                        const float coeff = reduction < m_Envelope ? attack : release;
                        m_Envelope = coeff * m_Envelope + (1.0f - coeff) * reduction;
                        deepest = std::min(deepest, m_Envelope);
                        const float compGain = DbToLinear(m_Envelope) * autoMakeup;
                        l *= compGain;
                        r *= compGain;
                    }
                    else
                    {
                        m_Envelope *= release;
                    }

                    // Silky analog high-frequency roll-off + gentle soft-clip ceiling.
                    l = std::tanh(m_ToneFilter[0].Process(l) * 0.9f) / 0.9f;
                    r = std::tanh(m_ToneFilter[1].Process(r) * 0.9f) / 0.9f;

                    left[n] = (dryL * (1.0f - mix) + l * mix) * output;
                    right[n] = (dryR * (1.0f - mix) + r * mix) * output;
                }
                m_GainReduction.store(-deepest, std::memory_order_relaxed);
            }

            void Restart() override
            {
                Reset();
                m_Started = false;
                m_Warmth = 0.55f;
                m_ToneHz = 7500.0f;
                m_Body[0] = {};
                m_Body[1] = {};
                m_ToneFilter[0] = {};
                m_ToneFilter[1] = {};
                m_Mix = {};
                m_Output = {};
            }

            void Reset() override
            {
                m_Body[0].Reset();
                m_Body[1].Reset();
                m_Dc[0].Reset();
                m_Dc[1].Reset();
                m_ToneFilter[0].Reset();
                m_ToneFilter[1].Reset();
                m_Envelope = 0.0f;
                m_Power = 0.0f;
            }

        private:
            Biquad m_Body[2];
            DcBlocker m_Dc[2];
            OnePoleLowPass m_ToneFilter[2];
            float m_Warmth = 0.55f;
            float m_ToneHz = 7500.0f;
            float m_Envelope = 0.0f;
            float m_Power = 0.0f;
            bool m_Started = false;
            GainRamp m_Mix, m_Output;
        };

        class StutterEffect final : public AudioEffect
        {
            enum { Division, Gate, Repeat, Mix, BPM };

        public:
            explicit StutterEffect(float sampleRate) : AudioEffect(AudioEffectType::Stutter, sampleRate)
            {
                // Enough for a 1/2-note slice at 40 BPM (2 beats * 1.5 s = 3.0 s).
                const size_t capacity = static_cast<size_t>(std::ceil(3.1 * static_cast<double>(sampleRate))) + 16;
                m_CaptureL.assign(capacity, 0.0f);
                m_CaptureR.assign(capacity, 0.0f);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                static constexpr double kDivBeats[5] = { 2.0, 1.0, 0.5, 0.25, 0.125 };
                const int divIdx = std::clamp(static_cast<int>(std::lround(Value(Division))), 0, 4);
                const double divBeats = kDivBeats[divIdx];
                const double bpm = std::clamp(static_cast<double>(Value(BPM)), 40.0, 240.0);
                const double beatSamples = (60.0 / bpm) * static_cast<double>(m_SampleRate);
                const double periodBeats = std::max(1.0, divBeats * 2.0);
                const uint64_t sliceLen = std::clamp<uint64_t>(static_cast<uint64_t>(std::llround(divBeats * beatSamples)), 16, m_CaptureL.size());
                const uint64_t periodLen = std::max<uint64_t>(sliceLen, static_cast<uint64_t>(std::llround(periodBeats * beatSamples)));

                const float gate = std::clamp(Value(Gate), 0.05f, 1.0f);
                const float gateSamples = gate * static_cast<float>(sliceLen);
                const float fadeSamples = std::min(static_cast<float>(sliceLen) * 0.25f, std::max(1.0f, 0.003f * m_SampleRate));

                float repeat, mix;
                const float repeatStep = m_Repeat.BeginLinear(std::clamp(Value(Repeat), 0.0f, 1.0f), repeat, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    repeat += repeatStep;
                    mix += mixStep;

                    const float inL = left[n];
                    const float inR = right[n];

                    const uint64_t posInPeriod = m_SampleCounter % periodLen;
                    const uint64_t posInSlice = posInPeriod % sliceLen;
                    float repL = inL, repR = inR;
                    if (posInPeriod < sliceLen)
                    {
                        m_CaptureL[static_cast<size_t>(posInSlice)] = inL;
                        m_CaptureR[static_cast<size_t>(posInSlice)] = inR;
                    }
                    else
                    {
                        repL = m_CaptureL[static_cast<size_t>(posInSlice)];
                        repR = m_CaptureR[static_cast<size_t>(posInSlice)];
                    }

                    const float sigL = inL * (1.0f - repeat) + repL * repeat;
                    const float sigR = inR * (1.0f - repeat) + repR * repeat;

                    float env = 1.0f;
                    if (gate < 0.999f || repeat > 0.01f)
                    {
                        const float pos = static_cast<float>(posInSlice);
                        if (pos >= gateSamples)
                        {
                            env = 0.0f;
                        }
                        else
                        {
                            if (pos < fadeSamples)
                            {
                                const float t = pos / fadeSamples;
                                env *= t * t * (3.0f - 2.0f * t);
                            }
                            const float rem = gateSamples - pos;
                            if (rem < fadeSamples)
                            {
                                const float t = rem / fadeSamples;
                                env *= t * t * (3.0f - 2.0f * t);
                            }
                        }
                    }

                    left[n] = inL * (1.0f - mix) + sigL * env * mix;
                    right[n] = inR * (1.0f - mix) + sigR * env * mix;
                    ++m_SampleCounter;
                }
            }

            void Restart() override
            {
                Reset();
                m_Repeat = {};
                m_Mix = {};
            }

            void Reset() override
            {
                std::fill(m_CaptureL.begin(), m_CaptureL.end(), 0.0f);
                std::fill(m_CaptureR.begin(), m_CaptureR.end(), 0.0f);
                m_SampleCounter = 0;
            }

        private:
            std::vector<float> m_CaptureL;
            std::vector<float> m_CaptureR;
            uint64_t m_SampleCounter = 0;
            GainRamp m_Repeat, m_Mix;
        };

        class MaximizerEffect final : public AudioEffect
        {
            enum { Amount, Preset, Mix, Output };

            struct PresetCurve
            {
                float LowFreq, LowDb;
                float MidFreq, MidQ, MidDb;
                float HighFreq, HighDb;
                float Drive;
                float Exciter;
            };

        public:
            explicit MaximizerEffect(float sampleRate) : AudioEffect(AudioEffectType::Maximizer, sampleRate)
            {
                m_Dc[0].Prepare(sampleRate);
                m_Dc[1].Prepare(sampleRate);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                static constexpr PresetCurve kPresets[4] = {
                    // A Warm: rich low-end warmth, smooth mids, silky air
                    { 130.0f, 4.5f, 1400.0f, 0.85f, 1.6f, 8000.0f, 2.4f, 2.4f, 0.25f },
                    // B Bright: crisp presence and sparkling top-end exciter
                    { 120.0f, 2.0f, 2800.0f, 1.0f,  3.2f, 8500.0f, 5.2f, 2.2f, 0.45f },
                    // C Punch: tight forward mid punch and energetic maximizer
                    { 140.0f, 3.6f, 1800.0f, 1.1f,  4.0f, 7500.0f, 3.0f, 3.0f, 0.35f },
                    // D Huge: bold smile curve with thick sub warmth and wide air
                    { 115.0f, 5.8f, 2200.0f, 0.8f,  2.6f, 9000.0f, 4.6f, 3.4f, 0.42f }
                };

                const int preset = std::clamp(static_cast<int>(std::lround(Value(Preset))), 0, 3);
                const float targetAmt = std::clamp(Value(Amount), 0.0f, 1.0f);
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                bool changed = !m_Started || preset != m_Preset;
                changed |= SmoothTowards(m_Amount, targetAmt, k, false);
                m_Preset = preset;
                m_Started = true;

                const PresetCurve& c = kPresets[m_Preset];
                if (changed)
                {
                    for (uint32_t ch = 0; ch < 2; ++ch)
                    {
                        m_Low[ch].Set(BiquadType::LowShelf, c.LowFreq, 0.707f, c.LowDb * m_Amount, m_SampleRate);
                        m_Mid[ch].Set(BiquadType::Peak, c.MidFreq, c.MidQ, c.MidDb * m_Amount, m_SampleRate);
                        m_High[ch].Set(BiquadType::HighShelf, c.HighFreq, 0.707f, c.HighDb * m_Amount, m_SampleRate);
                        m_AirSplit[ch].Set(BiquadType::HighPass, 3200.0f, 0.707f, 0.0f, m_SampleRate);
                    }
                }

                const float drive = 1.0f + m_Amount * c.Drive;
                const float makeup = 1.0f / std::max(0.65f, std::tanh(drive * 0.82f));
                const float exciterMix = m_Amount * c.Exciter;
                const float bias = m_Amount * 0.08f;
                const float dcBias = std::tanh(bias);

                float mix, output;
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                const float outStep = m_Output.Begin(Value(Output), output, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    mix += mixStep;
                    output += outStep;
                    const float dryL = left[n];
                    const float dryR = right[n];

                    float l = m_High[0].Process(m_Mid[0].Process(m_Low[0].Process(dryL)));
                    float r = m_High[1].Process(m_Mid[1].Process(m_Low[1].Process(dryR)));

                    if (exciterMix > 1e-4f)
                    {
                        const float airL = m_AirSplit[0].Process(l);
                        const float airR = m_AirSplit[1].Process(r);
                        l += (std::tanh(airL * 2.2f) - airL * 0.5f) * exciterMix;
                        r += (std::tanh(airR * 2.2f) - airR * 0.5f) * exciterMix;
                    }

                    if (m_Amount > 1e-4f)
                    {
                        l = m_Dc[0].Process((std::tanh(l * drive + bias) - dcBias) * makeup * 0.92f);
                        r = m_Dc[1].Process((std::tanh(r * drive + bias) - dcBias) * makeup * 0.92f);
                    }

                    left[n] = (dryL * (1.0f - mix) + l * mix) * output;
                    right[n] = (dryR * (1.0f - mix) + r * mix) * output;
                }
            }

            void Restart() override
            {
                Reset();
                m_Started = false;
                m_Preset = 0;
                m_Amount = 0.55f;
                m_Mix = {};
                m_Output = {};
            }

            void Reset() override
            {
                for (uint32_t ch = 0; ch < 2; ++ch)
                {
                    m_Low[ch].Reset();
                    m_Mid[ch].Reset();
                    m_High[ch].Reset();
                    m_AirSplit[ch].Reset();
                    m_Dc[ch].Reset();
                }
            }

        private:
            Biquad m_Low[2], m_Mid[2], m_High[2], m_AirSplit[2];
            DcBlocker m_Dc[2];
            int m_Preset = 0;
            float m_Amount = 0.55f;
            bool m_Started = false;
            GainRamp m_Mix, m_Output;
        };

        class TapeStopEffect final : public AudioEffect
        {
            enum { Mode, Rate, Depth, Mix };

        public:
            explicit TapeStopEffect(float sampleRate) : AudioEffect(AudioEffectType::TapeStop, sampleRate)
            {
                // 4.2 seconds covers 0.25 Hz cycles safely across all modes without allocation.
                const uint32_t cap = static_cast<uint32_t>(std::ceil(4.2f * sampleRate)) + 16;
                m_Delay[0].Resize(cap);
                m_Delay[1].Resize(cap);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const int mode = std::clamp(static_cast<int>(std::lround(Value(Mode))), 0, 2);
                const float rate = std::clamp(Value(Rate), 0.25f, 4.0f);
                const double phaseStep = static_cast<double>(rate) / static_cast<double>(m_SampleRate);
                const float cycleSamples = m_SampleRate / rate;
                const float maxDelay = static_cast<float>(m_Delay[0].MaxDelay());

                float depth, mix;
                const float depthStep = m_Depth.BeginLinear(std::clamp(Value(Depth), 0.0f, 1.0f), depth, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    depth += depthStep;
                    mix += mixStep;

                    const float dryL = left[n];
                    const float dryR = right[n];
                    m_Delay[0].Push(dryL);
                    m_Delay[1].Push(dryR);

                    const float p = static_cast<float>(m_Phase);
                    float wetL = dryL, wetR = dryR;

                    if (mode == 2) // Vinyl Dip: smooth click-free raised-cosine pitch dip & recovery
                    {
                        const float maxDip = std::min(maxDelay - 2.0f, std::min(0.18f * m_SampleRate, cycleSamples * 0.22f));
                        const float d = 1.0f + maxDip * depth * (0.5f - 0.5f * std::cos(kTwoPi * p));
                        wetL = m_Delay[0].Read(d);
                        wetR = m_Delay[1].Read(d);
                    }
                    else
                    {
                        // Half Speed (mode 0): linear read-delay ramp -> constant pitch down (up to -1 oct at depth=1).
                        // Tape Brake (mode 1): quadratic read-delay ramp -> smooth turntable brake deceleration.
                        const float curve = (mode == 0) ? (0.5f * p) : (0.46f * p * p);
                        const float d = std::clamp(1.0f + cycleSamples * depth * curve, 1.0f, maxDelay);
                        wetL = m_Delay[0].Read(d);
                        wetR = m_Delay[1].Read(d);

                        // Click-free raised-cosine crossfade back to fresh tap during the final 8% of the cycle.
                        constexpr float kFadeStart = 0.92f;
                        if (p > kFadeStart)
                        {
                            const float t = (p - kFadeStart) / (1.0f - kFadeStart);
                            const float fade = 0.5f - 0.5f * std::cos(kPi * t);
                            const float freshL = m_Delay[0].Read(1.0f);
                            const float freshR = m_Delay[1].Read(1.0f);
                            wetL = wetL * (1.0f - fade) + freshL * fade;
                            wetR = wetR * (1.0f - fade) + freshR * fade;
                        }
                    }

                    left[n] = dryL * (1.0f - mix) + wetL * mix;
                    right[n] = dryR * (1.0f - mix) + wetR * mix;

                    m_Phase += phaseStep;
                    if (m_Phase >= 1.0)
                        m_Phase -= std::floor(m_Phase);
                }
            }

            void Restart() override
            {
                Reset();
                m_Phase = 0.0;
                m_Depth = {};
                m_Mix = {};
            }

            void Reset() override
            {
                m_Delay[0].Reset();
                m_Delay[1].Reset();
            }

        private:
            DelayLine m_Delay[2];
            double m_Phase = 0.0;
            GainRamp m_Depth, m_Mix;
        };

        class StereoShaperEffect final : public AudioEffect
        {
            enum { Width, Spread, Balance, Mix };

        public:
            explicit StereoShaperEffect(float sampleRate) : AudioEffect(AudioEffectType::StereoShaper, sampleRate)
            {
                m_DelayR.Resize(static_cast<uint32_t>(std::ceil(0.030f * sampleRate)) + 8);
            }

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float targetSpread = std::clamp(Value(Spread), 0.0f, 25.0f) * 0.001f * m_SampleRate;
                if (!m_Started)
                {
                    m_SpreadSamples = targetSpread;
                    m_Started = true;
                }
                const float slew = 1.0f - SmoothingCoefficient(0.03f, m_SampleRate);

                float width, balance, mix;
                const float widthStep = m_Width.BeginLinear(std::clamp(Value(Width), 0.0f, 2.0f), width, frames);
                const float balStep = m_Balance.BeginLinear(std::clamp(Value(Balance), -1.0f, 1.0f), balance, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    width += widthStep;
                    balance += balStep;
                    mix += mixStep;
                    m_SpreadSamples += (targetSpread - m_SpreadSamples) * slew;

                    const float dryL = left[n];
                    const float dryR = right[n];
                    m_DelayR.Push(dryR);

                    float r = dryR;
                    if (m_SpreadSamples >= 1.0f)
                        r = m_DelayR.Read(m_SpreadSamples);
                    else if (m_SpreadSamples > 1e-4f)
                        r = dryR * (1.0f - m_SpreadSamples) + m_DelayR.Read(1.0f) * m_SpreadSamples;

                    const float mid = 0.5f * (dryL + r);
                    const float side = 0.5f * (dryL - r) * width;
                    float wetL = mid + side;
                    float wetR = mid - side;

                    const float gainL = balance > 0.0f ? (1.0f - balance) : 1.0f;
                    const float gainR = balance < 0.0f ? (1.0f + balance) : 1.0f;
                    wetL *= gainL;
                    wetR *= gainR;

                    left[n] = dryL * (1.0f - mix) + wetL * mix;
                    right[n] = dryR * (1.0f - mix) + wetR * mix;
                }
            }

            void Restart() override
            {
                Reset();
                m_Started = false;
                m_SpreadSamples = 0.0f;
                m_Width = {};
                m_Balance = {};
                m_Mix = {};
            }

            void Reset() override
            {
                m_DelayR.Reset();
            }

        private:
            DelayLine m_DelayR;
            float m_SpreadSamples = 0.0f;
            bool m_Started = false;
            GainRamp m_Width, m_Balance, m_Mix;
        };

        class TransientEffect final : public AudioEffect
        {
            enum { Attack, Sustain, Mix, Output };

        public:
            explicit TransientEffect(float sampleRate) : AudioEffect(AudioEffectType::Transient, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const float fastAtk = SmoothingCoefficient(0.0005f, m_SampleRate);
                const float fastRel = SmoothingCoefficient(0.018f, m_SampleRate);
                const float medAtk = SmoothingCoefficient(0.018f, m_SampleRate);
                const float medRel = SmoothingCoefficient(0.065f, m_SampleRate);
                const float slowAtk = SmoothingCoefficient(0.065f, m_SampleRate);
                const float slowRel = SmoothingCoefficient(0.280f, m_SampleRate);
                const float gainSmooth = SmoothingCoefficient(0.0012f, m_SampleRate);

                float attack, sustain, mix, output;
                const float atkStep = m_Attack.BeginLinear(std::clamp(Value(Attack), -1.0f, 1.0f), attack, frames);
                const float susStep = m_Sustain.BeginLinear(std::clamp(Value(Sustain), -1.0f, 1.0f), sustain, frames);
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                const float outStep = m_Output.Begin(Value(Output), output, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    attack += atkStep;
                    sustain += susStep;
                    mix += mixStep;
                    output += outStep;

                    const float dryL = left[n];
                    const float dryR = right[n];
                    const float peak = std::max(std::fabs(dryL), std::fabs(dryR));

                    m_Fast = (peak > m_Fast ? fastAtk : fastRel) * m_Fast + (1.0f - (peak > m_Fast ? fastAtk : fastRel)) * peak;
                    m_Med = (peak > m_Med ? medAtk : medRel) * m_Med + (1.0f - (peak > m_Med ? medAtk : medRel)) * peak;
                    m_Slow = (peak > m_Slow ? slowAtk : slowRel) * m_Slow + (1.0f - (peak > m_Slow ? slowAtk : slowRel)) * peak;

                    const float fastDb = LinearToDb(m_Fast + 1e-5f);
                    const float medDb = LinearToDb(m_Med + 1e-5f);
                    const float slowDb = LinearToDb(m_Slow + 1e-5f);

                    const float atkTransient = std::clamp(fastDb - medDb, 0.0f, 18.0f);
                    const float susBody = std::clamp(slowDb - fastDb, 0.0f, 18.0f);
                    const float targetDb = std::clamp(attack * atkTransient * 0.78f + sustain * susBody * 0.65f, -18.0f, 18.0f);

                    m_GainDb = gainSmooth * m_GainDb + (1.0f - gainSmooth) * targetDb;
                    const float g = DbToLinear(m_GainDb);

                    const float wetL = std::tanh(dryL * g * 0.9f) / 0.9f;
                    const float wetR = std::tanh(dryR * g * 0.9f) / 0.9f;

                    left[n] = (dryL * (1.0f - mix) + wetL * mix) * output;
                    right[n] = (dryR * (1.0f - mix) + wetR * mix) * output;
                }
            }

            void Restart() override
            {
                Reset();
                m_Attack = {};
                m_Sustain = {};
                m_Mix = {};
                m_Output = {};
            }

            void Reset() override
            {
                m_Fast = m_Med = m_Slow = 0.0f;
                m_GainDb = 0.0f;
            }

        private:
            float m_Fast = 0.0f, m_Med = 0.0f, m_Slow = 0.0f;
            float m_GainDb = 0.0f;
            GainRamp m_Attack, m_Sustain, m_Mix, m_Output;
        };

        class FormantEffect final : public AudioEffect
        {
            enum { Vowel, Resonance, Mix, Output };

        public:
            explicit FormantEffect(float sampleRate) : AudioEffect(AudioEffectType::Formant, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                // Classic talking vocal formant pairs (F1, F2) for A, E, I, O, U.
                static constexpr float kF1[5] = { 730.0f, 530.0f, 270.0f, 570.0f, 300.0f };
                static constexpr float kF2[5] = { 1090.0f, 1840.0f, 2290.0f, 840.0f, 870.0f };

                const float targetVowel = std::clamp(Value(Vowel), 0.0f, 4.0f);
                const float targetQ = std::clamp(Value(Resonance), 1.0f, 12.0f);
                const float k = m_Started ? BlockSmoothing(frames, m_SampleRate) : 1.0f;
                bool changed = !m_Started;
                changed |= SmoothTowards(m_Vowel, targetVowel, k, false);
                changed |= SmoothTowards(m_Q, targetQ, k, true);
                m_Started = true;

                if (changed)
                {
                    const int i0 = std::clamp(static_cast<int>(std::floor(m_Vowel)), 0, 4);
                    const int i1 = std::min(i0 + 1, 4);
                    const float frac = m_Vowel - static_cast<float>(i0);
                    const float f1 = kF1[i0] * std::pow(kF1[i1] / kF1[i0], frac);
                    const float f2 = kF2[i0] * std::pow(kF2[i1] / kF2[i0], frac);
                    for (uint32_t ch = 0; ch < 2; ++ch)
                    {
                        m_F1[ch].Set(BiquadType::BandPass, f1, m_Q, 0.0f, m_SampleRate);
                        m_F2[ch].Set(BiquadType::BandPass, f2, m_Q * 1.15f, 0.0f, m_SampleRate);
                    }
                }

                // Slight gain compensation for narrow Q bandpass filters.
                const float comp = 1.0f + 0.14f * std::sqrt(m_Q);
                float mix, output;
                const float mixStep = m_Mix.BeginLinear(std::clamp(Value(Mix), 0.0f, 1.0f), mix, frames);
                const float outStep = m_Output.Begin(Value(Output), output, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    mix += mixStep;
                    output += outStep;
                    const float dryL = left[n];
                    const float dryR = right[n];
                    const float wetL = (m_F1[0].Process(dryL) * 1.15f + m_F2[0].Process(dryL) * 0.85f) * comp;
                    const float wetR = (m_F1[1].Process(dryR) * 1.15f + m_F2[1].Process(dryR) * 0.85f) * comp;
                    left[n] = (dryL * (1.0f - mix) + wetL * mix) * output;
                    right[n] = (dryR * (1.0f - mix) + wetR * mix) * output;
                }
            }

            void Restart() override
            {
                Reset();
                m_Started = false;
                m_Vowel = 1.5f;
                m_Q = 5.0f;
                m_Mix = {};
                m_Output = {};
            }

            void Reset() override
            {
                for (uint32_t ch = 0; ch < 2; ++ch)
                {
                    m_F1[ch].Reset();
                    m_F2[ch].Reset();
                }
            }

        private:
            Biquad m_F1[2], m_F2[2];
            float m_Vowel = 1.5f;
            float m_Q = 5.0f;
            bool m_Started = false;
            GainRamp m_Mix, m_Output;
        };

        class TremoloEffect final : public AudioEffect
        {
            enum { Rate, Depth, Shape, Spread };

            static float EvalShape(int shape, float p)
            {
                switch (shape)
                {
                case 1: // Triangle
                    return 1.0f - std::fabs(2.0f * p - 1.0f);
                case 2: // Square (smooth 4% anti-click edges)
                {
                    constexpr float e = 0.04f;
                    if (p < e)
                    {
                        const float t = p / e;
                        return 0.5f - 0.5f * std::cos(kPi * t);
                    }
                    if (p < 0.5f - e) return 1.0f;
                    if (p < 0.5f + e)
                    {
                        const float t = (p - (0.5f - e)) / (2.0f * e);
                        return 0.5f + 0.5f * std::cos(kPi * t);
                    }
                    return 0.0f;
                }
                case 3: // Ramp (smooth 4% anti-click wrap)
                {
                    constexpr float e = 0.04f;
                    if (p > 1.0f - e)
                    {
                        const float t = (p - (1.0f - e)) / e;
                        return (1.0f - e) * (0.5f + 0.5f * std::cos(kPi * t));
                    }
                    return p;
                }
                default: // Sine
                    return 0.5f - 0.5f * std::cos(kTwoPi * p);
                }
            }

        public:
            explicit TremoloEffect(float sampleRate) : AudioEffect(AudioEffectType::Tremolo, sampleRate) {}

            void Process(float* left, float* right, uint32_t frames, const float*, const float*) override
            {
                const double step = static_cast<double>(std::clamp(Value(Rate), 0.25f, 16.0f)) / static_cast<double>(m_SampleRate);
                const int shape = std::clamp(static_cast<int>(std::lround(Value(Shape))), 0, 3);
                const float spread = std::clamp(Value(Spread), 0.0f, 1.0f) * 0.5f;

                float depth;
                const float depthStep = m_Depth.BeginLinear(std::clamp(Value(Depth), 0.0f, 1.0f), depth, frames);

                for (uint32_t n = 0; n < frames; ++n)
                {
                    depth += depthStep;
                    const float pL = static_cast<float>(m_Phase);
                    float pR = pL + spread;
                    if (pR >= 1.0f) pR -= 1.0f;

                    const float gainL = 1.0f - depth * EvalShape(shape, pL);
                    const float gainR = 1.0f - depth * EvalShape(shape, pR);
                    left[n] *= gainL;
                    right[n] *= gainR;

                    m_Phase += step;
                    if (m_Phase >= 1.0)
                        m_Phase -= std::floor(m_Phase);
                }
            }

            void Restart() override
            {
                Reset();
                m_Phase = 0.0;
                m_Depth = {};
            }

            void Reset() override {}

        private:
            double m_Phase = 0.0;
            GainRamp m_Depth;
        };
    }

    AudioEffect::AudioEffect(AudioEffectType type, float sampleRate) : m_Type(type), m_SampleRate(sampleRate)
    {
        for (const AudioEffectParameterInfo& parameter : GetAudioEffectInfo(type).Parameters)
            m_Values.push_back(parameter.Default);
    }

    const AudioEffectInfo& GetAudioEffectInfo(AudioEffectType type)
    {
        const std::vector<AudioEffectInfo>& infos = Infos();
        return infos[std::min(static_cast<size_t>(type), infos.size() - 1)];
    }

    std::string_view AudioEffectTypeToString(AudioEffectType type)
    {
        return type < AudioEffectType::Count ? std::string_view(GetAudioEffectInfo(type).Name) : std::string_view();
    }

    AudioEffectType AudioEffectTypeFromString(std::string_view name)
    {
        for (const AudioEffectInfo& info : Infos())
        {
            if (info.Name == name)
                return info.Type;
        }
        return AudioEffectType::Count;
    }

    int32_t FindAudioEffectParameter(AudioEffectType type, std::string_view name)
    {
        if (type >= AudioEffectType::Count)
            return -1;
        const std::vector<AudioEffectParameterInfo>& parameters = GetAudioEffectInfo(type).Parameters;
        for (size_t i = 0; i < parameters.size(); ++i)
        {
            if (parameters[i].Name == name)
                return static_cast<int32_t>(i);
        }
        return -1;
    }

    std::unique_ptr<AudioEffect> CreateAudioEffect(AudioEffectType type, float sampleRate, const AudioClip* impulse)
    {
        std::unique_ptr<AudioEffect> effect;
        switch (type)
        {
        case AudioEffectType::EQ: effect = std::make_unique<EqEffect>(sampleRate); break;
        case AudioEffectType::Filter: effect = std::make_unique<FilterEffect>(sampleRate); break;
        case AudioEffectType::Compressor: effect = std::make_unique<CompressorEffect>(sampleRate); break;
        case AudioEffectType::Limiter: effect = std::make_unique<LimiterEffect>(sampleRate); break;
        case AudioEffectType::Gate: effect = std::make_unique<GateEffect>(sampleRate); break;
        case AudioEffectType::Delay: effect = std::make_unique<DelayEffect>(sampleRate); break;
        case AudioEffectType::Reverb: effect = std::make_unique<ReverbEffect>(sampleRate); break;
        case AudioEffectType::ConvolutionReverb: effect = std::make_unique<ConvolutionEffect>(sampleRate, impulse); break;
        case AudioEffectType::Chorus:
        case AudioEffectType::Flanger: effect = std::make_unique<ModulatedDelayEffect>(type, sampleRate); break;
        case AudioEffectType::Phaser: effect = std::make_unique<PhaserEffect>(sampleRate); break;
        case AudioEffectType::Distortion: effect = std::make_unique<DistortionEffect>(sampleRate); break;
        case AudioEffectType::Bitcrusher: effect = std::make_unique<BitcrusherEffect>(sampleRate); break;
        case AudioEffectType::AutoPan: effect = std::make_unique<AutoPanEffect>(sampleRate); break;
        case AudioEffectType::Butter: effect = std::make_unique<ButterEffect>(sampleRate); break;
        case AudioEffectType::Stutter: effect = std::make_unique<StutterEffect>(sampleRate); break;
        case AudioEffectType::Maximizer: effect = std::make_unique<MaximizerEffect>(sampleRate); break;
        case AudioEffectType::TapeStop: effect = std::make_unique<TapeStopEffect>(sampleRate); break;
        case AudioEffectType::StereoShaper: effect = std::make_unique<StereoShaperEffect>(sampleRate); break;
        case AudioEffectType::Transient: effect = std::make_unique<TransientEffect>(sampleRate); break;
        case AudioEffectType::Formant: effect = std::make_unique<FormantEffect>(sampleRate); break;
        case AudioEffectType::Tremolo: effect = std::make_unique<TremoloEffect>(sampleRate); break;
        default: return nullptr;
        }
        effect->Reset();
        return effect;
    }
}
