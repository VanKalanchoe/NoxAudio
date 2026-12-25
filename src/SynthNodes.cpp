// Instrument voices as single audio-graph nodes: Synth Voice (subtractive), FM Voice, Plucked String, Struck Voice (piano, mallets,
// bells), Drum Voice. Each plays one note at a time: Frequency, Note On, Note Off, Velocity in; stereo sound and On Done out -- what an
// instrument graph (Music.h) and a game's sound graph both need. No state allocates: a pooled voice restarts for free.

#include "AudioNodeHelpers.h"

#include <array>

namespace NoxAudio
{
    namespace
    {
        using namespace NodeHelpers;

        constexpr float kDone = 0.0004f; // -68 dB: an envelope below it has ended

        // The per-sample factor that falls by 60 dB in `seconds`.
        float DecayFactor(float seconds, float rate) { return std::exp(-6.9078f / std::max(seconds * rate, 1.0f)); }

        // Attack (linear), decay to the sustain level and release (exponential: Decay and Release are the time to fall 60 dB).
        struct Envelope
        {
            enum Phase : uint8_t { Idle, Attack, Decay, Release } Stage = Idle;
            float Value = 0.0f;
            float AttackStep = 0.0f, DecayFall = 0.0f, ReleaseFall = 0.0f, Sustain = 0.0f;
            void Set(float attack, float decay, float sustain, float release, float rate)
            {
                AttackStep = 1.0f / std::max(attack * rate, 1.0f);
                DecayFall = DecayFactor(decay, rate);
                ReleaseFall = DecayFactor(release, rate);
                Sustain = std::clamp(sustain, 0.0f, 1.0f);
            }
            void On() { Stage = Attack; }
            void Off() { if (Stage != Idle) Stage = Release; }
            // True in the sample it ends.
            bool Tick()
            {
                switch (Stage)
                {
                case Attack:
                    Value += AttackStep;
                    if (Value >= 1.0f)
                    {
                        Value = 1.0f;
                        Stage = Decay;
                    }
                    return false;
                case Decay:
                    Value = Sustain + (Value - Sustain) * DecayFall;
                    if (Sustain <= 0.0f && Value < kDone)
                        break;
                    return false;
                case Release:
                    Value *= ReleaseFall;
                    if (Value < kDone)
                        break;
                    return false;
                default:
                    return false;
                }
                Value = 0.0f;
                Stage = Idle;
                return true;
            }
        };

        // Andrew Simper's state variable filter: stable while its cutoff moves every sample.
        struct Svf
        {
            float S1 = 0.0f, S2 = 0.0f;
            struct Coefficients { float A1, A2, A3, K; };
            static Coefficients Make(float frequency, float resonance, float rate)
            {
                const float g = std::tan(kPi * std::clamp(frequency, 16.0f, rate * 0.45f) / rate);
                const float k = 2.0f - 1.96f * std::clamp(resonance, 0.0f, 1.0f);
                const float a1 = 1.0f / (1.0f + g * (g + k));
                return { a1, g * a1, g * g * a1, k };
            }
            float Low = 0.0f, Band = 0.0f, High = 0.0f;
            void Tick(float in, const Coefficients& c)
            {
                const float v3 = in - S2;
                const float v1 = c.A1 * S1 + c.A2 * v3;
                const float v2 = S2 + c.A2 * S1 + c.A3 * v3;
                S1 = 2.0f * v1 - S1;
                S2 = 2.0f * v2 - S2;
                Low = v2;
                Band = v1;
                High = in - c.K * v1 - v2;
            }
        };

        float Wrap(float phase) { return phase - std::floor(phase); }

        // One band-limited oscillator sample: 0 Saw, 1 Square (pulse), 2 Triangle, 3 Sine.
        float OscillatorSample(int32_t waveform, float p, float dt, float width)
        {
            switch (waveform)
            {
            case 0:
                return 2.0f * p - 1.0f - PolyBlep(p, dt);
            case 1:
                return (p < width ? 1.0f : -1.0f) + PolyBlep(p, dt) - PolyBlep(Wrap(p + 1.0f - width), dt) - (2.0f * width - 1.0f);
            case 2:
                return 4.0f * std::fabs(p - 0.5f) - 1.0f + 8.0f * dt * (PolyBlamp(Wrap(p + 0.5f), dt) - PolyBlamp(p, dt));
            default:
                return std::sin(kTwoPi * p);
            }
        }

        // The note events of a block, in order; Handle(kind) with 0 Note On, 1 Note Off.
        struct NoteEvents
        {
            Event Events[kMaxTriggersPerBlock * 2];
            uint32_t Count, Next = 0;
            explicit NoteEvents(AudioNodeRun& run) : Count(MergeEvents(run.Trigger(1), run.Trigger(2), Events)) {}
            bool Take(uint32_t frame, uint8_t& kind)
            {
                if (Next >= Count || Events[Next].Frame != frame)
                    return false;
                kind = Events[Next++].Kind;
                return true;
            }
        };

        std::vector<PinSpec> VoiceInputs(std::vector<PinSpec> more)
        {
            std::vector<PinSpec> pins = { F("Frequency", 440.0f), T("Note On"), T("Note Off"), F("Velocity", 0.8f, 0.0f, 1.0f) };
            pins.insert(pins.end(), more.begin(), more.end());
            return pins;
        }
        std::vector<NodePinDesc> VoiceOutputs() { return { { "Out Left", "Audio" }, { "Out Right", "Audio" }, { "On Done", "Trigger" } }; }

        // ---- Synth Voice ------------------------------------------------------------------------------------------------------

        // Up to seven detuned oscillators spread over the stereo field, a sub octave and noise -> drive -> a low pass whose cutoff an
        // envelope, the velocity and the key move -> the loudness envelope. Vibrato fades in after its delay; Glide slides between
        // the notes of a legato phrase.
        struct SynthVoice
        {
            enum Pin : uint32_t
            {
                Frequency, NoteOn, NoteOff, Velocity, Detune, Spread, PulseWidth, PulseMotion, Sub, NoiseLevel, Drive, Cutoff, Resonance,
                FilterEnvelope, KeyTracking, FilterAttack, FilterDecay, FilterSustain, Attack, Decay, Sustain, Release, VibratoRate,
                VibratoDepth, VibratoDelay, Glide, Level
            };
            struct State
            {
                int32_t Waveform = 0, Unison = 1, Slope = 0;
                std::array<float, 7> Phase{};
                float SubPhase = 0.0f, MotionPhase = 0.0f, VibratoPhase = 0.0f;
                float Pitch = 0.0f; // log2 of the frequency now
                bool Sounding = false;
                float Age = 0.0f; // seconds since Note On
                Envelope Amp, Filter;
                std::array<Svf, 2> Left, Right;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Waveform = setup.Int("Waveform", 0);
                state.Unison = std::clamp(setup.Int("Unison", 1), 1, 7);
                state.Slope = setup.Int("Slope", 0);
                state.Rng.Seed(SeedOf(setup));
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const float rate = run.SampleRate();
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                const float target = std::log2(std::max(run.Float(Frequency), 1.0f) * run.VoicePitch());
                const float glide = run.Float(Glide) > 0.0005f ? 1.0f - std::exp(-3.0f / (run.Float(Glide) * rate)) : 1.0f;
                state.Amp.Set(run.Float(Attack), run.Float(Decay), run.Float(Sustain), run.Float(Release), rate);
                state.Filter.Set(run.Float(FilterAttack), run.Float(FilterDecay), run.Float(FilterSustain), run.Float(Release), rate);
                const int count = state.Unison;
                std::array<float, 7> ratio{}, gainLeft{}, gainRight{};
                const float each = 1.0f / std::sqrt(static_cast<float>(count));
                for (int i = 0; i < count; ++i)
                {
                    const float place = count > 1 ? 2.0f * static_cast<float>(i) / static_cast<float>(count - 1) - 1.0f : 0.0f;
                    ratio[i] = std::exp2(place * run.Float(Detune) / 1200.0f);
                    // (neighbours on opposite sides, so the pitch does not lean to one)
                    const float pan = (i % 2 ? -1.0f : 1.0f) * std::fabs(place) * std::clamp(run.Float(Spread), 0.0f, 1.0f);
                    gainLeft[i] = each * std::sqrt(1.0f - pan);
                    gainRight[i] = each * std::sqrt(1.0f + pan);
                }
                const float level = run.Float(Level) * velocity;
                const float drive = std::max(run.Float(Drive), 0.0f);
                const float preGain = 1.0f + drive * 6.5f;
                const float bias = std::min(drive * 0.15f, 0.25f);
                const float dcBias = std::tanh(bias);
                const float postGain = drive > 0.0f ? 1.0f / std::tanh(std::min(preGain, 8.0f)) : 1.0f;
                const float octaves = run.Float(FilterEnvelope) * (0.4f + 0.75f * velocity);
                const float cutoffBase = std::log2(std::max(run.Float(Cutoff), 16.0f));
                NoteEvents events(run);
                Svf::Coefficients filter{};
                for (uint32_t n = 0; n < N; ++n)
                {
                    uint8_t kind;
                    while (events.Take(n, kind))
                    {
                        if (kind == 1)
                        {
                            state.Amp.Off();
                            state.Filter.Off();
                            continue;
                        }
                        if (!state.Sounding)
                        {
                            state.Pitch = target;
                            for (float& phase : state.Phase)
                                phase = count > 1 ? state.Rng.Unit() : 0.25f; // (a lone wave starts at the same place each note)
                        }
                        state.Sounding = true;
                        state.Age = 0.0f;
                        state.Amp.On();
                        state.Filter.On();
                    }
                    if (!state.Sounding)
                    {
                        left[n] = right[n] = 0.0f;
                        continue;
                    }
                    state.Pitch += (target - state.Pitch) * glide;
                    const float vibratoIn = std::clamp((state.Age - run.Float(VibratoDelay)) * 3.0f, 0.0f, 1.0f);
                    const float vibrato = std::sin(kTwoPi * state.VibratoPhase) * vibratoIn * run.Float(VibratoDepth) / 1200.0f;
                    state.VibratoPhase = Wrap(state.VibratoPhase + run.Float(VibratoRate) / rate);
                    state.MotionPhase = Wrap(state.MotionPhase + 0.37f / rate);
                    state.Age += 1.0f / rate;
                    const float frequency = std::exp2(state.Pitch + vibrato);
                    const float width = std::clamp(run.Float(PulseWidth) + 0.4f * run.Float(PulseMotion) * std::sin(kTwoPi * state.MotionPhase), 0.05f, 0.95f);
                    float l = 0.0f, r = 0.0f;
                    for (int i = 0; i < count; ++i)
                    {
                        const float dt = std::min(frequency * ratio[i] / rate, 0.45f);
                        const float value = OscillatorSample(state.Waveform, state.Phase[i], dt, width);
                        state.Phase[i] = Wrap(state.Phase[i] + dt);
                        l += value * gainLeft[i];
                        r += value * gainRight[i];
                    }
                    const float subStep = std::min(frequency * 0.5f / rate, 0.45f);
                    float centre = std::sin(kTwoPi * state.SubPhase) * run.Float(Sub);
                    state.SubPhase = Wrap(state.SubPhase + subStep);
                    centre += state.Rng.Bipolar() * run.Float(NoiseLevel);
                    l += centre;
                    r += centre;
                    if (drive > 0.0f)
                    {
                        l = (std::tanh(l * preGain + bias) - dcBias) * postGain;
                        r = (std::tanh(r * preGain + bias) - dcBias) * postGain;
                    }
                    const bool ended = state.Amp.Tick();
                    state.Filter.Tick();
                    if (n % 16 == 0)
                        filter = Svf::Make(std::exp2(cutoffBase + octaves * state.Filter.Value + run.Float(KeyTracking) * (state.Pitch - 8.0313f)),
                                           run.Float(Resonance), rate); // (tracking is around C4)
                    state.Left[0].Tick(l, filter);
                    state.Right[0].Tick(r, filter);
                    l = state.Left[0].Low;
                    r = state.Right[0].Low;
                    if (state.Slope == 1)
                    {
                        const Svf::Coefficients second = Svf::Coefficients{ filter };
                        state.Left[1].Tick(l, second);
                        state.Right[1].Tick(r, second);
                        l = state.Left[1].Low;
                        r = state.Right[1].Low;
                    }
                    left[n] = l * state.Amp.Value * level;
                    right[n] = r * state.Amp.Value * level;
                    if (ended)
                    {
                        state.Sounding = false;
                        run.TriggerOut(2).Add(n);
                    }
                }
            }
        };

        // ---- FM Voice ---------------------------------------------------------------------------------------------------------

        // Two pairs of sines, each a carrier whose phase a modulator bends (Chowning's FM, as classic digital pianos and bells are built): the
        // first is the body, the second -- shorter, at another ratio -- the tine, the hammer, the shimmer.
        struct FMVoice
        {
            enum Pin : uint32_t
            {
                Frequency, NoteOn, NoteOff, Velocity, Carrier, Ratio, Index, IndexDecay, IndexSustain, Carrier2, Ratio2, Index2, Level2, Decay2,
                Attack, Decay, Sustain, Release, TremoloRate, TremoloDepth, Level
            };
            struct State
            {
                std::array<float, 4> Phase{};
                float TremoloPhase = 0.0f;
                float Bend = 0.0f;        // the first modulator's envelope, 1 -> 0
                float Second = 0.0f;      // the second pair's envelope
                float SecondIn = 0.0f;    // its 1 ms attack
                bool Sounding = false;
                Envelope Amp;
                Ramp Pitch;
            };
            static void Init(State&, AudioNodeSetup&) {}
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const float rate = run.SampleRate();
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                state.Amp.Set(run.Float(Attack), run.Float(Decay), run.Float(Sustain), run.Float(Release), rate);
                const float bendFall = DecayFactor(run.Float(IndexDecay), rate), secondFall = DecayFactor(run.Float(Decay2), rate);
                float frequency;
                const float step = state.Pitch.Begin(std::max(run.Float(Frequency), 1.0f) * run.VoicePitch(), frequency);
                // High notes bend less (their side bands would fold over), soft ones too.
                const float scale = std::min(std::pow(330.0f / std::max(frequency, 60.0f), 0.35f), 1.5f) * (0.25f + 0.9f * velocity);
                auto limited = [&](float ratio, float index) // (no side band above what the rate can carry)
                { return std::min(index * scale, std::max(0.0f, (rate * 0.42f / frequency - 1.0f) / std::max(ratio, 0.25f) - 1.0f)); };
                const float index1 = limited(run.Float(Ratio), run.Float(Index)), index2 = limited(run.Float(Ratio2), run.Float(Index2));
                const float level = run.Float(Level) * velocity;
                NoteEvents events(run);
                for (uint32_t n = 0; n < N; ++n, frequency += step)
                {
                    uint8_t kind;
                    while (events.Take(n, kind))
                    {
                        if (kind == 1)
                        {
                            state.Amp.Off();
                            continue;
                        }
                        if (!state.Sounding)
                            state.Phase = {};
                        state.Sounding = true;
                        state.Bend = state.Second = 1.0f;
                        state.SecondIn = 0.0f;
                        state.Amp.On();
                    }
                    if (!state.Sounding)
                    {
                        left[n] = right[n] = 0.0f;
                        continue;
                    }
                    const float dt = frequency / rate;
                    auto advance = [&](int i, float ratio) { state.Phase[i] = Wrap(state.Phase[i] + dt * ratio); };
                    const float sustain = run.Float(IndexSustain);
                    const float bend = index1 * (sustain + (1.0f - sustain) * state.Bend);
                    float value = std::sin(kTwoPi * state.Phase[0] + bend * std::sin(kTwoPi * state.Phase[1]));
                    state.SecondIn = std::min(state.SecondIn + 1000.0f / rate, 1.0f);
                    value += run.Float(Level2) * state.Second * state.SecondIn *
                             std::sin(kTwoPi * state.Phase[2] + index2 * state.Second * std::sin(kTwoPi * state.Phase[3]));
                    advance(0, run.Float(Carrier));
                    advance(1, run.Float(Ratio));
                    advance(2, run.Float(Carrier2));
                    advance(3, run.Float(Ratio2));
                    state.Bend *= bendFall;
                    state.Second *= secondFall;
                    const bool ended = state.Amp.Tick();
                    value *= state.Amp.Value * level;
                    // The tremolo swings between the speakers, as a suitcase piano's.
                    const float sway = run.Float(TremoloDepth) * std::sin(kTwoPi * state.TremoloPhase);
                    state.TremoloPhase = Wrap(state.TremoloPhase + run.Float(TremoloRate) / rate);
                    left[n] = value * (1.0f + sway);
                    right[n] = value * (1.0f - sway);
                    if (ended)
                    {
                        state.Sounding = false;
                        run.TriggerOut(2).Add(n);
                    }
                }
            }
        };

        // ---- Plucked String -----------------------------------------------------------------------------------------------------

        // Karplus-Strong as Jaffe and Smith extended it: a burst of noise, notched where the string is plucked and softer at low
        // velocity, runs round a delay line one period long and loses its highs on every turn. A wooden body rings along (three
        // resonances). Note Off lays the hand on the string.
        struct PluckedString
        {
            enum Pin : uint32_t { Frequency, NoteOn, NoteOff, Velocity, Brightness, DecayTime, PickPosition, Body, Damping, Level };
            static constexpr uint32_t kLength = 8192; // (12 Hz at 96 kHz)
            struct State
            {
                std::array<float, kLength> Line{};
                uint32_t Write = 0;
                float LoopLow = 0.0f;
                float DcIn = 0.0f, DcOut = 0.0f;
                std::array<float, 2048> Burst{};
                uint32_t BurstLength = 0, BurstAt = 0;
                bool Held = false, Sounding = false;
                float Power = 0.0f;
                std::array<AudioDSP::Biquad, 3> Wood;
                AudioDSP::OnePoleLowPass Side; // (the body's delay differs on the two sides: a little width)
                Ramp Pitch;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Rng.Seed(SeedOf(setup));
                const float rate = setup.SampleRate();
                state.Wood[0].Set(AudioDSP::BiquadType::BandPass, 108.0f, 6.0f, 0.0f, rate);
                state.Wood[1].Set(AudioDSP::BiquadType::BandPass, 215.0f, 7.0f, 0.0f, rate);
                state.Wood[2].Set(AudioDSP::BiquadType::BandPass, 430.0f, 6.0f, 0.0f, rate);
                state.Side.Set(1800.0f, rate);
            }
            static void Pluck(State& state, float period, float velocity, float brightness, float pick)
            {
                const uint32_t length = std::clamp(static_cast<uint32_t>(period), 2u, static_cast<uint32_t>(state.Burst.size()));
                // Noise through a low pass that opens with the velocity, minus itself a pick's distance later (a comb: the partials
                // with a node under the pick are missing), its mean taken off.
                const float open = std::clamp(0.12f + brightness * (0.25f + 0.6f * velocity), 0.05f, 1.0f);
                float low = 0.0f;
                std::array<float, 2048> noise;
                for (int pass = 0; pass < 2; ++pass) // (the second starts where the first ended: the burst is periodic)
                    for (uint32_t i = 0; i < length; ++i)
                    {
                        if (pass == 0)
                            noise[i] = state.Rng.Bipolar();
                        low += (noise[i] - low) * open;
                        state.Burst[i] = low;
                    }
                const uint32_t offset = std::clamp(static_cast<uint32_t>(pick * static_cast<float>(length)), 1u, length - 1);
                noise = state.Burst;
                float mean = 0.0f, power = 0.0f;
                for (uint32_t i = 0; i < length; ++i)
                {
                    state.Burst[i] = noise[i] - noise[(i + length - offset) % length];
                    mean += state.Burst[i] / static_cast<float>(length);
                }
                for (uint32_t i = 0; i < length; ++i)
                {
                    state.Burst[i] -= mean;
                    power += state.Burst[i] * state.Burst[i] / static_cast<float>(length);
                }
                const float gain = 0.32f / std::sqrt(std::max(power, 1e-9f)); // (every pluck as loud, whatever its noise was)
                for (uint32_t i = 0; i < length; ++i)
                    state.Burst[i] *= gain;
                state.BurstLength = length;
                state.BurstAt = 0;
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const float rate = run.SampleRate();
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                const float brightness = std::clamp(run.Float(Brightness), 0.0f, 1.0f);
                float frequency;
                const float step = state.Pitch.Begin(std::clamp(std::max(run.Float(Frequency), 1.0f) * run.VoicePitch(), 20.0f, rate * 0.2f), frequency);
                // The loop's low pass y += (x - y) * a and its delay at the note's pitch, taken off the line so the string is in tune.
                const float omega = kTwoPi * frequency / rate;
                // High strings die sooner.
                const float decay = std::max(run.Float(DecayTime), 0.05f) * std::clamp(std::pow(220.0f / frequency, 0.6f), 0.15f, 1.6f);
                const float turn = std::exp(-6.9078f / (decay * frequency)); // what a turn leaves of the fundamental
                // The low pass takes some of the fundamental as well, and `open` gives it back; but it takes nothing at 0 Hz, so a loop
                // that gives back more than it may lose would grow without end. The low pass is held where it alone takes at most half
                // (in dB) of what a turn may lose: (1-k)^2 / (1 - 2k cos w + k^2) = turn, solved for k.
                const float room = 1.0f + turn * (1.0f - std::cos(omega)) / std::max(1.0f - turn, 1.0e-6f);
                const float most = room - std::sqrt(room * room - 1.0f);
                const float keep = std::min(std::clamp(0.42f - 0.36f * brightness, 0.02f, 0.6f), most);
                const float delayOfLow = std::atan2(keep * std::sin(omega), 1.0f - keep * std::cos(omega)) / omega;
                const float gainOfLow = (1.0f - keep) / std::sqrt(1.0f - 2.0f * keep * std::cos(omega) + keep * keep);
                const float open = std::min(turn / gainOfLow, 0.99999f);
                const float hand = std::exp(-6.9078f / (std::max(run.Float(Damping), 0.02f) * frequency)) / gainOfLow;
                const float body = std::clamp(run.Float(Body), 0.0f, 1.0f);
                const float level = run.Float(Level) * velocity;
                NoteEvents events(run);
                float peak = 0.0f;
                for (uint32_t n = 0; n < N; ++n, frequency += step)
                {
                    uint8_t kind;
                    while (events.Take(n, kind))
                    {
                        state.Held = kind == 0;
                        if (kind == 0)
                        {
                            Pluck(state, rate / frequency, velocity, brightness, std::clamp(run.Float(PickPosition), 0.02f, 0.5f));
                            state.Sounding = true;
                        }
                    }
                    if (!state.Sounding)
                    {
                        left[n] = right[n] = 0.0f;
                        continue;
                    }
                    const float delay = std::clamp(rate / frequency - delayOfLow, 3.0f, static_cast<float>(kLength - 4));
                    // (third-order Lagrange: flat enough that the string's highs do not depend on the pitch's fraction)
                    const uint32_t whole = static_cast<uint32_t>(delay) - 1;
                    const float d = delay - static_cast<float>(whole);
                    auto tap = [&](uint32_t back) { return state.Line[(state.Write + kLength - back) % kLength]; };
                    const float x = tap(whole) * (-(d - 1.0f) * (d - 2.0f) * (d - 3.0f) / 6.0f) + tap(whole + 1) * (d * (d - 2.0f) * (d - 3.0f) / 2.0f) +
                                    tap(whole + 2) * (-d * (d - 1.0f) * (d - 3.0f) / 2.0f) + tap(whole + 3) * (d * (d - 1.0f) * (d - 2.0f) / 6.0f);
                    state.LoopLow = x + (state.LoopLow - x) * keep;
                    float value = state.LoopLow * (state.Held ? open : std::min(hand, open));
                    if (state.BurstAt < state.BurstLength)
                        value += state.Burst[state.BurstAt++];
                    state.Line[state.Write] = value;
                    state.Write = (state.Write + 1) % kLength;
                    const float blocked = value - state.DcIn + 0.9985f * state.DcOut;
                    state.DcIn = value;
                    state.DcOut = blocked;
                    const float wood = state.Wood[0].Process(blocked) * 1.3f + state.Wood[1].Process(blocked) + state.Wood[2].Process(blocked) * 0.8f;
                    const float side = state.Side.Process(blocked) * 0.12f;
                    const float sound = blocked * (1.0f - 0.35f * body) + wood * body;
                    left[n] = (sound + side) * level;
                    right[n] = (sound - side) * level;
                    peak = std::max(peak, std::fabs(value));
                }
                if (state.Sounding)
                {
                    state.Power = std::max(peak, state.Power * 0.7f); // (over a few blocks: a low string's period is longer than one)
                    if (state.Power < kDone && state.BurstAt >= state.BurstLength)
                    {
                        state.Sounding = false;
                        run.TriggerOut(2).Add(N - 1);
                    }
                }
            }
        };

        // ---- Struck Voice -------------------------------------------------------------------------------------------------------

        // A struck string, bar or bell as the sum of its partials: each a sine that dies at its own pace, louder and brighter with the
        // velocity. The piano's partials are stretched by the string's stiffness and doubled by the unison string beside it, a hair
        // out of tune: the slow beating and the long second half of its decay.
        struct StruckVoice
        {
            enum Pin : uint32_t { Frequency, NoteOn, NoteOff, Velocity, Brightness, DecayScale, Damping, Level };
            enum Model : int32_t { Piano, Marimba, Vibraphone, Glockenspiel, MusicBox, Kalimba, TubularBells, SteelDrum };
            static constexpr uint32_t kPartials = 48;
            struct Partial
            {
                float Re = 0.0f, Im = 0.0f;     // the rotating phasor; Im is the sound
                float Cos = 0.0f, Sin = 0.0f;   // one sample's turn and decay
                float Left = 0.0f, Right = 0.0f;
                float Ratio = 1.0f;
                float Decay = 1.0f;             // the time to fall 60 dB
            };
            struct State
            {
                int32_t Kind = Piano;
                std::array<Partial, kPartials> Partials;
                uint32_t Count = 0;
                float Pitch = 0.0f;       // the frequency the turns are for
                bool Held = false, Sounding = false;
                float Knock = 0.0f, KnockFall = 0.0f, KnockLow = 0.0f, KnockCutoff = 0.1f; // the mallet's own noise
                float Attack = 0.0f, AttackStep = 1.0f;
                float Release = 1.0f;     // falls once the damper is on
                float MotorPhase = 0.0f;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Kind = std::clamp(setup.Int("Model", 0), 0, 7);
                state.Rng.Seed(SeedOf(setup));
            }
            static void Turn(State& state, float frequency, float rate)
            {
                state.Pitch = frequency;
                for (uint32_t i = 0; i < state.Count; ++i)
                {
                    Partial& p = state.Partials[i];
                    const float angle = kTwoPi * std::min(frequency * p.Ratio, rate * 0.49f) / rate;
                    const float fall = DecayFactor(p.Decay, rate);
                    p.Cos = std::cos(angle) * fall;
                    p.Sin = std::sin(angle) * fall;
                }
            }
            static void Strike(State& state, float frequency, float velocity, float brightness, float decayScale, float rate)
            {
                state.Count = 0;
                const float key = 12.0f * std::log2(frequency / 261.63f); // semitones from C4
                auto add = [&](float ratio, float gain, float decay, float pan)
                {
                    if (state.Count >= kPartials || frequency * ratio > rate * 0.45f || gain < 1e-5f)
                        return;
                    Partial& p = state.Partials[state.Count++];
                    p = {};
                    p.Ratio = ratio;
                    p.Decay = std::max(decay * decayScale, 0.01f);
                    p.Left = gain * std::sqrt(std::clamp(1.0f - pan, 0.0f, 2.0f));
                    p.Right = gain * std::sqrt(std::clamp(1.0f + pan, 0.0f, 2.0f));
                    p.Re = 1.0f;
                };
                const float bright = std::clamp(brightness, 0.0f, 1.0f);
                float knock = 0.0f, knockSeconds = 0.01f, knockCutoff = 2000.0f, attack = 0.0008f;
                switch (state.Kind)
                {
                case Piano:
                {
                    const float stiffness = 0.00035f * std::exp2(key / 9.0f * (key > 0.0f ? 1.0f : 0.35f));
                    const float hammer = (600.0f + 5200.0f * bright * (0.15f + velocity * velocity)) * std::exp2(key / 60.0f);
                    const float decay = std::clamp(9.0f * std::exp2(-key / 20.0f), 0.8f, 16.0f);
                    const float place = std::clamp(key / 48.0f, -1.0f, 1.0f) * 0.3f; // (low strings on the left, as a player hears them)
                    float total = 0.0f;
                    for (int pass = 0; pass < 2; ++pass)
                        for (int n = 1; n <= 24; ++n)
                        {
                            const float number = static_cast<float>(n);
                            const float stretch = number * std::sqrt((1.0f + stiffness * number * number) / (1.0f + stiffness));
                            const float strike = std::fabs(std::sin(kPi * number * 0.123f)) + 0.04f;
                            const float gain = strike / number * std::exp(-(frequency * stretch) / hammer) * (n == 1 ? 1.15f : 1.0f);
                            if (pass == 0)
                            {
                                if (frequency * stretch < rate * 0.45f)
                                    total += gain;
                                continue;
                            }
                            const float life = decay / (1.0f + 0.28f * (number - 1.0f));
                            const float side = (n % 2 ? 0.18f : -0.18f);
                            const float level = 0.62f * gain / std::max(total, 1e-4f);
                            add(stretch, level * 0.72f, life * 0.38f, place - side);
                            add(stretch * (1.0f + 0.00022f + 0.00008f * static_cast<float>(n % 3)), level * 0.28f, life, place + side);
                        }
                    knock = 0.05f + 0.05f * velocity;
                    knockSeconds = 0.05f;
                    knockCutoff = 900.0f;
                    attack = 0.0012f;
                    break;
                }
                case Marimba:
                    add(1.0f, 0.62f, 1.1f * std::exp2(-key / 16.0f), 0.0f);
                    add(3.93f, 0.16f * (0.4f + bright * velocity * 1.4f), 0.22f * std::exp2(-key / 20.0f), 0.15f);
                    add(9.3f, 0.06f * bright * velocity, 0.07f, -0.15f);
                    knock = 0.1f;
                    knockSeconds = 0.018f;
                    knockCutoff = 1400.0f;
                    break;
                case Vibraphone:
                    add(1.0f, 0.52f, 7.0f * std::exp2(-key / 24.0f), 0.0f);
                    add(4.0f, 0.13f * (0.4f + bright * velocity * 1.4f), 2.0f * std::exp2(-key / 24.0f), 0.2f);
                    add(10.7f, 0.05f * bright * velocity, 0.5f, -0.2f);
                    knock = 0.03f;
                    knockCutoff = 2500.0f;
                    attack = 0.0015f;
                    break;
                case Glockenspiel:
                    add(1.0f, 0.42f, 3.6f * std::exp2(-(key - 24.0f) / 24.0f), 0.0f);
                    add(2.756f, 0.16f * (0.5f + bright), 1.3f, 0.25f);
                    add(5.404f, 0.09f * (0.3f + bright * velocity), 0.5f, -0.25f);
                    add(8.933f, 0.04f * bright, 0.2f, 0.1f);
                    knock = 0.03f;
                    knockSeconds = 0.004f;
                    knockCutoff = 9000.0f;
                    break;
                case MusicBox:
                    add(1.0f, 0.44f, 2.6f * std::exp2(-(key - 12.0f) / 18.0f), -0.1f);
                    add(1.0014f, 0.12f, 3.0f * std::exp2(-(key - 12.0f) / 18.0f), 0.1f);
                    add(2.003f, 0.09f * (0.4f + bright), 1.1f, 0.2f);
                    add(6.267f, 0.06f * bright, 0.18f, -0.2f);
                    knock = 0.05f;
                    knockSeconds = 0.003f;
                    knockCutoff = 7000.0f;
                    break;
                case Kalimba:
                    add(1.0f, 0.58f, 1.7f * std::exp2(-key / 20.0f), 0.0f);
                    add(2.01f, 0.05f, 0.7f, 0.1f);
                    add(5.92f, 0.09f * (0.3f + bright * velocity), 0.16f, 0.2f);
                    add(8.0f, 0.03f * bright, 0.09f, -0.2f);
                    knock = 0.14f;
                    knockSeconds = 0.025f;
                    knockCutoff = 500.0f;
                    break;
                case TubularBells:
                {
                    // The bar's modes, the note heard between them (their missing fundamental at 1).
                    constexpr float kRatios[8] = { 0.5f, 1.0f, 2.0f, 3.01f, 4.17f, 5.43f, 6.8f, 8.21f };
                    constexpr float kGains[8] = { 0.08f, 0.1f, 0.3f, 0.2f, 0.15f, 0.09f, 0.05f, 0.03f };
                    for (int i = 0; i < 8; ++i)
                        add(kRatios[i], kGains[i] * (i > 3 ? 0.4f + bright * velocity * 1.2f : 1.0f), 9.0f / (1.0f + 0.45f * static_cast<float>(i)), i % 2 ? 0.15f : -0.15f);
                    knock = 0.04f;
                    knockCutoff = 3500.0f;
                    break;
                }
                default: // Steel Drum
                    add(1.0f, 0.42f, 1.5f * std::exp2(-key / 30.0f), 0.0f);
                    add(1.996f, 0.24f * (0.5f + velocity * 0.6f), 1.1f, 0.2f);
                    add(3.01f, 0.12f * (0.3f + bright * velocity), 0.7f, -0.2f);
                    add(4.02f, 0.07f * bright, 0.45f, 0.1f);
                    add(6.2f, 0.03f * bright, 0.2f, -0.1f);
                    knock = 0.05f;
                    knockCutoff = 2500.0f;
                    attack = 0.004f;
                    break;
                }
                state.Knock = knock;
                state.KnockFall = DecayFactor(knockSeconds * 2.0f, rate);
                state.KnockCutoff = 1.0f - std::exp(-kTwoPi * knockCutoff / rate);
                state.KnockLow = 0.0f;
                state.Attack = 0.0f;
                state.AttackStep = 1.0f / std::max(attack * rate, 1.0f);
                state.Release = 1.0f;
                Turn(state, frequency, rate);
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const float rate = run.SampleRate();
                const float frequency = std::clamp(std::max(run.Float(Frequency), 1.0f) * run.VoicePitch(), 10.0f, rate * 0.4f);
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                if (state.Sounding && std::fabs(frequency - state.Pitch) > 0.001f)
                    Turn(state, frequency, rate); // (the partials keep turning from where they are: no click)
                const float damper = DecayFactor(std::max(run.Float(Damping), 0.02f), rate);
                const bool damps = run.Float(Damping) < 9.99f; // 10: Note Off does nothing, it rings out
                const float level = run.Float(Level) * (0.12f + 0.88f * velocity) * (velocity > 0.0f ? 1.0f : 0.0f);
                NoteEvents events(run);
                float peak = 0.0f;
                for (uint32_t n = 0; n < N; ++n)
                {
                    uint8_t kind;
                    while (events.Take(n, kind))
                    {
                        state.Held = kind == 0;
                        if (kind == 0)
                        {
                            Strike(state, frequency, velocity, run.Float(Brightness), std::max(run.Float(DecayScale), 0.05f), rate);
                            state.Sounding = true;
                        }
                    }
                    if (!state.Sounding)
                    {
                        left[n] = right[n] = 0.0f;
                        continue;
                    }
                    float l = 0.0f, r = 0.0f;
                    for (uint32_t i = 0; i < state.Count; ++i)
                    {
                        Partial& p = state.Partials[i];
                        const float re = p.Re * p.Cos - p.Im * p.Sin;
                        p.Im = p.Re * p.Sin + p.Im * p.Cos;
                        p.Re = re;
                        l += p.Im * p.Left;
                        r += p.Im * p.Right;
                    }
                    state.KnockLow += (state.Rng.Bipolar() * state.Knock - state.KnockLow) * state.KnockCutoff;
                    state.Knock *= state.KnockFall;
                    if (!state.Held && damps)
                        state.Release *= damper;
                    state.Attack = std::min(state.Attack + state.AttackStep, 1.0f);
                    const float gain = state.Release * state.Attack * level;
                    float motorLeft = 1.0f, motorRight = 1.0f;
                    if (state.Kind == Vibraphone) // the fans in the tubes
                    {
                        const float sway = 0.22f * std::sin(kTwoPi * state.MotorPhase);
                        state.MotorPhase = Wrap(state.MotorPhase + 4.6f / rate);
                        motorLeft += sway;
                        motorRight += sway * 0.6f;
                    }
                    left[n] = (l * motorLeft + state.KnockLow) * gain;
                    right[n] = (r * motorRight + state.KnockLow) * gain;
                    peak = std::max(peak, (std::fabs(l) + std::fabs(r) + state.Knock) * state.Release);
                }
                if (state.Sounding)
                {
                    float left60 = state.Knock;
                    for (uint32_t i = 0; i < state.Count; ++i)
                        left60 += std::sqrt(state.Partials[i].Re * state.Partials[i].Re + state.Partials[i].Im * state.Partials[i].Im) *
                                  std::max(state.Partials[i].Left, state.Partials[i].Right);
                    if (left60 * state.Release < kDone)
                    {
                        state.Sounding = false;
                        run.TriggerOut(2).Add(N - 1);
                    }
                }
            }
        };

        // ---- Drum Voice ---------------------------------------------------------------------------------------------------------

        enum DrumKind : int32_t
        {
            ByKey, Kick, Snare, Rim, Clap, ClosedHat, OpenHat, LowTom, MidTom, HighTom, Crash, Ride, Shaker, Tambourine, Cowbell, LowConga,
            HighConga, Woodblock, Triangle
        };
        // General MIDI's drum keys.
        DrumKind DrumOfKey(int32_t key)
        {
            switch (key)
            {
            case 35: case 36: return Kick;
            case 38: case 40: return Snare;
            case 37: return Rim;
            case 39: return Clap;
            case 42: case 44: return ClosedHat;
            case 46: return OpenHat;
            case 41: case 43: case 45: return LowTom;
            case 47: case 48: return MidTom;
            case 50: return HighTom;
            case 49: case 52: case 55: case 57: return Crash;
            case 51: case 53: case 59: return Ride;
            case 54: return Tambourine;
            case 56: return Cowbell;
            case 61: case 64: case 66: case 68: return LowConga;
            case 60: case 62: case 63: case 65: case 67: return HighConga;
            case 69: case 70: case 82: return Shaker;
            case 75: case 76: case 77: return Woodblock;
            case 80: case 81: return Triangle;
            default: return ByKey;
            }
        }

        // One drum hit: a drum head (a sine whose pitch falls, with its second mode), metal (six square waves no scale holds, as the
        // classic analog drum machine cymbals), noise and wood, mixed and shaped per drum and kit.
        struct DrumVoice
        {
            enum Pin : uint32_t { Frequency, NoteOn, NoteOff, Velocity, Tune, DecayScale, Tone, Level };
            struct Recipe
            {
                // the head: from .. to Hz, how fast it falls (s), how long it rings (s), its loudness; a second mode above it
                float From = 100, To = 50, Fall = 0.03f, Ring = 0.3f, Head = 0, Second = 0, SecondRatio = 1.6f;
                // the noise: band (Hz, how wide), how long, its loudness, its attack (s); how many bursts it comes in
                float Band = 1000, Width = 1.0f, NoiseRing = 0.1f, Noise = 0, NoiseAttack = 0.0005f;
                int Bursts = 1;
                // the metal: base (Hz), high pass (Hz), how long, its loudness
                float Metal = 540, MetalLow = 7000, MetalRing = 0.05f, MetalLevel = 0;
                float Click = 0;         // the beater
                float Drive = 0;
                float Pan = 0;
            };
            struct State
            {
                int32_t Drum = ByKey, Kit = 0;
                Recipe R;
                bool Sounding = false;
                float Phase = 0, Phase2 = 0, Sweep = 0, Head = 0, NoiseLevel = 0, NoiseIn = 0, MetalLevel = 0, ClickLevel = 0;
                uint32_t Age = 0;
                std::array<float, 6> MetalPhase{};
                std::array<Svf, 2> Band;     // left, right noise
                std::array<Svf, 2> MetalBand;
                Svf Tonal;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Drum = setup.Int("Drum", 0);
                state.Kit = std::clamp(setup.Int("Kit", 0), 0, 2);
                state.Rng.Seed(SeedOf(setup));
            }
            static Recipe RecipeOf(int32_t drum, int32_t kit)
            {
                Recipe r;
                const bool electronic = kit == 1, hand = kit == 2;
                switch (drum)
                {
                case Kick:
                    if (electronic)      { r.From = 210; r.To = 44; r.Fall = 0.035f; r.Ring = 0.55f; r.Head = 0.95f; r.Click = 0.25f; r.Drive = 0.8f; }
                    else if (hand)       { r.From = 130; r.To = 68; r.Fall = 0.02f; r.Ring = 0.26f; r.Head = 0.8f; r.Noise = 0.1f; r.Band = 350; r.NoiseRing = 0.05f; }
                    else                 { r.From = 165; r.To = 54; r.Fall = 0.022f; r.Ring = 0.32f; r.Head = 0.92f; r.Second = 0.12f; r.Click = 0.3f; r.Noise = 0.12f; r.Band = 2600; r.NoiseRing = 0.02f; r.Drive = 0.35f; }
                    break;
                case Snare:
                    if (electronic)      { r.From = 260; r.To = 185; r.Fall = 0.02f; r.Ring = 0.13f; r.Head = 0.42f; r.Second = 0.5f; r.SecondRatio = 1.78f; r.Noise = 0.5f; r.Band = 3800; r.Width = 1.5f; r.NoiseRing = 0.22f; r.Drive = 0.3f; }
                    else if (hand)       { r.From = 330; r.To = 235; r.Fall = 0.01f; r.Ring = 0.1f; r.Head = 0.35f; r.Second = 0.3f; r.Noise = 0.42f; r.Band = 1900; r.Width = 1.4f; r.NoiseRing = 0.09f; }
                    else                 { r.From = 240; r.To = 196; r.Fall = 0.012f; r.Ring = 0.16f; r.Head = 0.42f; r.Second = 0.55f; r.SecondRatio = 1.59f; r.Noise = 0.55f; r.Band = 3000; r.Width = 1.8f; r.NoiseRing = 0.24f; r.Click = 0.18f; }
                    break;
                case Rim:       r.From = 1750; r.To = 1680; r.Ring = 0.045f; r.Head = 0.4f; r.Second = 0.5f; r.SecondRatio = 0.48f; r.Noise = 0.16f; r.Band = 3500; r.NoiseRing = 0.02f; r.Pan = 0.15f; break;
                case Clap:      r.Noise = 0.75f; r.Band = 1350; r.Width = 0.7f; r.NoiseRing = electronic ? 0.32f : 0.2f; r.Bursts = 4; break;
                case ClosedHat:
                    if (hand)            { r.Noise = 0.3f; r.Band = 6800; r.Width = 0.9f; r.NoiseRing = 0.06f; r.NoiseAttack = 0.012f; r.Pan = 0.25f; }
                    else                 { r.MetalLevel = 0.42f; r.MetalRing = electronic ? 0.06f : 0.085f; r.Noise = 0.16f; r.Band = 9500; r.NoiseRing = 0.05f; r.Pan = 0.25f; }
                    break;
                case OpenHat:
                    if (hand)            { r.Noise = 0.34f; r.Band = 6200; r.Width = 1.0f; r.NoiseRing = 0.2f; r.NoiseAttack = 0.02f; r.Pan = 0.25f; }
                    else                 { r.MetalLevel = 0.42f; r.MetalRing = 0.55f; r.Noise = 0.13f; r.Band = 9000; r.NoiseRing = 0.4f; r.Pan = 0.25f; }
                    break;
                case LowTom:    r.From = 128; r.To = 88; r.Fall = 0.06f; r.Ring = 0.5f; r.Head = 0.8f; r.Second = 0.2f; r.SecondRatio = 1.5f; r.Click = 0.12f; r.Noise = 0.06f; r.Band = 900; r.Pan = 0.3f; break;
                case MidTom:    r.From = 178; r.To = 126; r.Fall = 0.055f; r.Ring = 0.42f; r.Head = 0.75f; r.Second = 0.2f; r.SecondRatio = 1.5f; r.Click = 0.12f; r.Noise = 0.06f; r.Band = 1100; break;
                case HighTom:   r.From = 236; r.To = 172; r.Fall = 0.05f; r.Ring = 0.36f; r.Head = 0.7f; r.Second = 0.2f; r.SecondRatio = 1.5f; r.Click = 0.12f; r.Noise = 0.06f; r.Band = 1300; r.Pan = -0.3f; break;
                case Crash:     r.MetalLevel = 0.3f; r.Metal = 600; r.MetalLow = 4200; r.MetalRing = 1.9f; r.Noise = 0.34f; r.Band = 6500; r.Width = 1.8f; r.NoiseRing = 1.3f; r.Pan = -0.3f; break;
                case Ride:      r.MetalLevel = 0.2f; r.Metal = 780; r.MetalLow = 5500; r.MetalRing = 1.5f; r.From = 3150; r.To = 3140; r.Ring = 0.5f; r.Head = 0.07f; r.Second = 0.8f; r.SecondRatio = 1.47f; r.Noise = 0.06f; r.Band = 9000; r.NoiseRing = 0.05f; r.Pan = -0.25f; break;
                case Shaker:    r.Noise = 0.4f; r.Band = 7200; r.Width = 0.8f; r.NoiseRing = 0.09f; r.NoiseAttack = 0.022f; r.Pan = 0.3f; break;
                case Tambourine:r.MetalLevel = 0.3f; r.Metal = 1310; r.MetalLow = 8000; r.MetalRing = 0.28f; r.Noise = 0.2f; r.Band = 8800; r.NoiseRing = 0.12f; r.NoiseAttack = 0.004f; r.Pan = -0.2f; break;
                case Cowbell:   r.From = 565; r.To = 560; r.Ring = 0.28f; r.Head = 0.4f; r.Second = 0.8f; r.SecondRatio = 1.48f; r.Drive = 1.4f; r.Pan = 0.2f; break;
                case LowConga:  r.From = 215; r.To = 188; r.Fall = 0.015f; r.Ring = 0.3f; r.Head = 0.7f; r.Second = 0.14f; r.SecondRatio = 2.2f; r.Noise = 0.1f; r.Band = 1500; r.NoiseRing = 0.02f; r.Pan = 0.2f; break;
                case HighConga: r.From = 338; r.To = 300; r.Fall = 0.012f; r.Ring = 0.2f; r.Head = 0.65f; r.Second = 0.16f; r.SecondRatio = 2.2f; r.Noise = 0.14f; r.Band = 2200; r.NoiseRing = 0.02f; r.Pan = -0.2f; break;
                case Woodblock: r.From = 1080; r.To = 1020; r.Fall = 0.006f; r.Ring = 0.075f; r.Head = 0.6f; r.Second = 0.35f; r.SecondRatio = 1.51f; r.Pan = 0.15f; break;
                case Triangle:  r.From = 4650; r.To = 4650; r.Ring = 1.4f; r.Head = 0.14f; r.Second = 0.7f; r.SecondRatio = 1.63f; r.MetalLevel = 0.03f; r.MetalRing = 0.6f; r.Pan = -0.2f; break;
                default: break;
                }
                return r;
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const float rate = run.SampleRate();
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                const float tune = SemitonesToRatio(run.Float(Tune)) * run.VoicePitch();
                const float stretch = std::max(run.Float(DecayScale), 0.05f);
                const float tone = std::exp2(run.Float(Tone));
                const float level = run.Float(Level) * velocity;
                NoteEvents events(run);
                Recipe& r = state.R;
                Svf::Coefficients band{}, metal{};
                float sweepFall = 0, headFall = 0, noiseFall = 0, metalFall = 0, noiseStep = 1;
                const float clickFall = DecayFactor(0.006f, rate);
                auto prepare = [&]()
                {
                    // (hits get brighter with the velocity, as real ones do)
                    band = Svf::Make(r.Band * tone * tune * (0.75f + 0.3f * velocity), 1.0f - std::min(r.Width, 1.9f) * 0.5f, rate);
                    metal = Svf::Make(r.MetalLow * tone * (0.85f + 0.2f * velocity), 0.1f, rate);
                    sweepFall = DecayFactor(r.Fall * 6.9f, rate);
                    headFall = DecayFactor(r.Ring * stretch * 1.6f, rate);
                    noiseFall = DecayFactor(r.NoiseRing * stretch * 1.6f, rate);
                    metalFall = DecayFactor(r.MetalRing * stretch * 1.6f, rate);
                    noiseStep = 1.0f / std::max(r.NoiseAttack * rate, 1.0f);
                };
                prepare();
                for (uint32_t n = 0; n < N; ++n)
                {
                    uint8_t kind;
                    while (events.Take(n, kind))
                    {
                        if (kind == 1)
                            continue; // (a drum rings out)
                        const int32_t key = static_cast<int32_t>(std::lround(69.0f + 12.0f * std::log2(std::max(run.Float(Frequency), 1.0f) / 440.0f)));
                        const int32_t drum = state.Drum == ByKey ? DrumOfKey(key) : state.Drum;
                        r = RecipeOf(drum, state.Kit);
                        prepare();
                        state.Sounding = true;
                        state.Phase = state.Phase2 = 0.0f;
                        state.Sweep = 1.0f;
                        state.Head = r.Head;
                        state.NoiseLevel = r.Noise;
                        state.NoiseIn = 0.0f;
                        state.MetalLevel = r.MetalLevel;
                        state.ClickLevel = r.Click * velocity;
                        state.Age = 0;
                        for (float& phase : state.MetalPhase)
                            phase = state.Rng.Unit();
                    }
                    if (!state.Sounding)
                    {
                        left[n] = right[n] = 0.0f;
                        continue;
                    }
                    const float frequency = std::min((r.To + (r.From - r.To) * state.Sweep) * tune, rate * 0.4f);
                    float centre = state.Head * (std::sin(kTwoPi * state.Phase) + r.Second * std::sin(kTwoPi * state.Phase2));
                    state.Phase = Wrap(state.Phase + frequency / rate);
                    state.Phase2 = Wrap(state.Phase2 + std::min(frequency * r.SecondRatio, rate * 0.45f) / rate);
                    state.Sweep *= sweepFall;
                    state.Head *= headFall;
                    centre += state.ClickLevel * state.Rng.Bipolar();
                    state.ClickLevel *= clickFall;
                    if (r.Drive > 0.0f)
                        centre = std::tanh(centre * (1.0f + 2.0f * r.Drive)) / std::tanh(1.0f + 2.0f * r.Drive);

                    float l = 0.0f, h = 0.0f;
                    if (state.NoiseLevel > 0.0f)
                    {
                        // A clap: a few hands within 30 ms, then the room.
                        float shape = 1.0f;
                        if (r.Bursts > 1)
                        {
                            const float at = static_cast<float>(state.Age) / rate / 0.0105f;
                            shape = at < static_cast<float>(r.Bursts - 1) ? std::exp(-3.5f * (at - std::floor(at))) : 1.0f;
                        }
                        state.NoiseIn = std::min(state.NoiseIn + noiseStep, 1.0f);
                        const float common = state.Rng.Bipolar();
                        state.Band[0].Tick(common * 0.8f + state.Rng.Bipolar() * 0.6f, band);
                        state.Band[1].Tick(common * 0.8f + state.Rng.Bipolar() * 0.6f, band);
                        const float gain = state.NoiseLevel * state.NoiseIn * shape * 1.7f;
                        l = state.Band[0].Band * gain;
                        h = state.Band[1].Band * gain;
                        if (r.Bursts <= 1 || static_cast<float>(state.Age) / rate > 0.0105f * static_cast<float>(r.Bursts - 1))
                            state.NoiseLevel *= noiseFall;
                    }
                    if (state.MetalLevel > 0.0f)
                    {
                        constexpr float kMetal[6] = { 1.0f, 1.342f, 1.2312f, 1.6532f, 1.9523f, 2.1523f };
                        float sum[2] = {};
                        for (int i = 0; i < 6; ++i)
                        {
                            const float dt = std::min(r.Metal * kMetal[i] * tune / rate, 0.4f);
                            sum[i % 2] += OscillatorSample(1, state.MetalPhase[i], dt, 0.5f);
                            state.MetalPhase[i] = Wrap(state.MetalPhase[i] + dt);
                        }
                        state.MetalBand[0].Tick(sum[0] * 0.3f + sum[1] * 0.12f, metal);
                        state.MetalBand[1].Tick(sum[1] * 0.3f + sum[0] * 0.12f, metal);
                        l += state.MetalBand[0].High * state.MetalLevel;
                        h += state.MetalBand[1].High * state.MetalLevel;
                        state.MetalLevel *= metalFall;
                    }
                    left[n] = (centre + l) * std::sqrt(1.0f - r.Pan) * level;
                    right[n] = (centre + h) * std::sqrt(1.0f + r.Pan) * level;
                    ++state.Age;
                }
                if (state.Sounding && state.Head + state.NoiseLevel + state.MetalLevel + state.ClickLevel < kDone)
                {
                    state.Sounding = false;
                    run.TriggerOut(2).Add(N - 1);
                }
            }
        };
    }

    void RegisterSynthNodeTypes()
    {
        {
            NodeTypeDesc desc = Desc("Synth Voice", "Instruments", VoiceInputs({
                F("Detune", 12.0f, 0.0f, 60.0f), F("Spread", 0.6f, 0.0f, 1.0f), F("Pulse Width", 0.5f, 0.05f, 0.95f), F("Pulse Motion", 0.0f, 0.0f, 1.0f),
                F("Sub", 0.0f, 0.0f, 1.0f), F("Noise", 0.0f, 0.0f, 1.0f), F("Drive", 0.0f, 0.0f, 2.0f), F("Cutoff", 1200.0f, 40.0f, 18000.0f),
                F("Resonance", 0.15f, 0.0f, 1.0f), F("Filter Envelope", 1.5f, -4.0f, 6.0f), F("Key Tracking", 0.4f, 0.0f, 1.0f),
                F("Filter Attack", 0.005f), F("Filter Decay", 0.8f), F("Filter Sustain", 0.3f, 0.0f, 1.0f),
                F("Attack", 0.005f), F("Decay", 0.8f), F("Sustain", 0.7f, 0.0f, 1.0f), F("Release", 0.3f),
                F("Vibrato Rate", 5.2f, 0.0f, 12.0f), F("Vibrato Depth", 0.0f, 0.0f, 100.0f), F("Vibrato Delay", 0.3f), F("Glide", 0.0f),
                F("Level", 0.3f, 0.0f, 1.0f) }), VoiceOutputs());
            Option(desc, "Waveform", { "Saw", "Square", "Triangle", "Sine" });
            Property(desc, "Unison", int32_t(1));
            desc.PropertyRanges["Unison"] = { 1.0f, 7.0f };
            Option(desc, "Slope", { "12 dB", "24 dB" }, 1);
            Property(desc, "Seed", int32_t(-1));
            Register<SynthVoice>(std::move(desc));
        }
        Register<FMVoice>(Desc("FM Voice", "Instruments", VoiceInputs({
            F("Carrier", 1.0f, 0.5f, 8.0f), F("Ratio", 1.0f, 0.25f, 16.0f), F("Index", 1.2f, 0.0f, 10.0f), F("Index Decay", 1.5f), F("Index Sustain", 0.2f, 0.0f, 1.0f),
            F("Carrier 2", 1.0f, 0.5f, 16.0f), F("Ratio 2", 14.0f, 0.25f, 16.0f), F("Index 2", 0.5f, 0.0f, 10.0f), F("Level 2", 0.25f, 0.0f, 1.0f), F("Decay 2", 0.4f),
            F("Attack", 0.002f), F("Decay", 3.0f), F("Sustain", 0.0f, 0.0f, 1.0f), F("Release", 0.3f), F("Tremolo Rate", 4.5f, 0.0f, 12.0f),
            F("Tremolo Depth", 0.0f, 0.0f, 1.0f), F("Level", 0.35f, 0.0f, 1.0f) }), VoiceOutputs()));
        {
            NodeTypeDesc desc = Desc("Plucked String", "Instruments", VoiceInputs({
                F("Brightness", 0.5f, 0.0f, 1.0f), F("Decay", 4.0f, 0.1f, 20.0f), F("Pick Position", 0.18f, 0.02f, 0.5f), F("Body", 0.5f, 0.0f, 1.0f),
                F("Damping", 0.25f, 0.02f, 5.0f), F("Level", 0.6f, 0.0f, 1.0f) }), VoiceOutputs());
            Property(desc, "Seed", int32_t(-1));
            Register<PluckedString>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Struck Voice", "Instruments", VoiceInputs({
                F("Brightness", 0.5f, 0.0f, 1.0f), F("Decay Scale", 1.0f, 0.1f, 4.0f), F("Damping", 0.25f, 0.02f, 10.0f), F("Level", 0.7f, 0.0f, 1.0f) }),
                VoiceOutputs());
            Option(desc, "Model", { "Piano", "Marimba", "Vibraphone", "Glockenspiel", "Music Box", "Kalimba", "Tubular Bells", "Steel Drum" });
            Property(desc, "Seed", int32_t(-1));
            Register<StruckVoice>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Drum Voice", "Instruments", VoiceInputs({
                F("Tune", 0.0f, -24.0f, 24.0f), F("Decay Scale", 1.0f, 0.1f, 4.0f), F("Tone", 0.0f, -2.0f, 2.0f), F("Level", 0.7f, 0.0f, 1.0f) }), VoiceOutputs());
            Option(desc, "Drum", { "By Key", "Kick", "Snare", "Rim", "Clap", "Closed Hat", "Open Hat", "Low Tom", "Mid Tom", "High Tom", "Crash", "Ride",
                                   "Shaker", "Tambourine", "Cowbell", "Low Conga", "High Conga", "Woodblock", "Triangle" });
            Option(desc, "Kit", { "Studio", "Electronic", "Hand" });
            Property(desc, "Seed", int32_t(-1));
            Register<DrumVoice>(std::move(desc));
        }
    }
}
