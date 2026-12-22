// Building blocks of instruments that behave like real ones, as separate audio-graph nodes an instrument's graph joins and a user can
// open and change: an Exciter (finger, pick, hammer, mallet, hand) sets a String or a Modal Resonator going, whose sound a Body
// radiates; Bowed Strings is a section of players; Shaker the beads of a shaker; Key Trigger picks the pieces of a kit by key.
// The values are those of the real thing: milliseconds of contact, seconds to fall 60 dB, the string's inharmonicity.
// Nothing here allocates while it plays; a pooled voice restarts for free.

#include "AudioNodeHelpers.h"

#include <array>

namespace NoxAudio
{
    namespace
    {
        using namespace NodeHelpers;

        constexpr float kSilent = 0.0002f; // -74 dB: what is quieter has ended

        float DecayFactor(float seconds, float rate) { return std::exp(-6.9078f / std::max(seconds * rate, 1.0f)); }
        float Wrap(float phase) { return phase - std::floor(phase); }

        // ---- Exciter ----------------------------------------------------------------------------------------------------------

        // The touch: a push of a few milliseconds. The harder it is, the shorter it gets, so the sound gets brighter and not only
        // louder. Strike is a hammer, mallet or hand; Pluck lets a string go that was pulled aside (its partials fall with their
        // number). Contact is the noise of the touch itself (a nail, a key, skin on skin), for the body and not for the string.
        struct Exciter
        {
            enum Pin : uint32_t { Trigger, Frequency, Velocity, ContactTime, Sensitivity, KeyFollow, Noise, NoiseTone, NoiseTime, Variation, Level };
            struct State
            {
                bool Pluck = false;
                bool Sounding = false;
                float At = 0.0f, Width = 1.0f, Force = 0.0f, Slope = 1.0f, Tail = 0.0f;
                float NoiseLevel = 0.0f, NoiseFall = 0.0f;
                Biquad Tone;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Pluck = setup.Int("Kind", 0) == 1;
                state.Rng.Seed(SeedOf(setup));
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* out = run.AudioOut(0);
                float* contact = run.AudioOut(1);
                const AudioTriggers& triggers = run.Trigger(Trigger);
                if (!state.Sounding && !triggers.Any())
                {
                    std::fill(out, out + N, 0.0f);
                    std::fill(contact, contact + N, 0.0f);
                    return;
                }
                const float rate = run.SampleRate();
                uint32_t next = 0;
                for (uint32_t n = 0; n < N; ++n)
                {
                    while (next < triggers.Count && triggers.Offsets[next] == n)
                    {
                        ++next;
                        const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                        const float frequency = std::max(run.Float(Frequency) * run.VoicePitch(), 20.0f);
                        const float vary = std::clamp(run.Float(Variation), 0.0f, 1.0f);
                        const float milliseconds = run.Float(ContactTime) * std::exp2(-2.0f * (velocity - 0.5f) * run.Float(Sensitivity)) *
                                                   std::pow(261.6f / frequency, run.Float(KeyFollow)) * (1.0f + 0.25f * vary * state.Rng.Bipolar());
                        state.Width = std::max(milliseconds * 0.001f * rate, 2.0f);
                        state.At = 0.0f;
                        state.Force = velocity * (1.0f + 0.12f * vary * state.Rng.Bipolar()) * run.Float(Level);
                        state.Slope = 1.0f - std::exp(-kTwoPi * 0.7f * frequency / rate);
                        state.NoiseLevel = run.Float(Noise) * state.Force * (0.6f + 0.6f * velocity) * (1.0f + 0.4f * vary * state.Rng.Bipolar());
                        state.NoiseFall = DecayFactor(run.Float(NoiseTime), rate);
                        state.Tone.Set(BiquadType::BandPass, std::clamp(run.Float(NoiseTone) * (0.8f + 0.4f * velocity), 40.0f, rate * 0.4f), 0.9f, 0.0f, rate);
                        state.Sounding = true;
                    }
                    if (!state.Sounding)
                    {
                        out[n] = contact[n] = 0.0f;
                        continue;
                    }
                    float push = 0.0f;
                    if (state.At < state.Width)
                    {
                        push = (1.0f - std::cos(kTwoPi * (state.At + 0.5f) / state.Width)) / state.Width * state.Force; // (its area is the force)
                        state.At += 1.0f;
                    }
                    state.Tail += (push - state.Tail) * state.Slope;
                    contact[n] = state.Tone.Process(state.Rng.Bipolar()) * state.NoiseLevel;
                    state.NoiseLevel *= state.NoiseFall;
                    out[n] = state.Pluck ? state.Tail * 1.75f : push;
                }
                if (state.At >= state.Width && state.NoiseLevel < 1.0e-5f && std::fabs(state.Tail) < 1.0e-9f)
                    state.Sounding = false;
            }
        };

        // ---- String -----------------------------------------------------------------------------------------------------------

        // One to three strings of a note as waveguides: what comes in runs round, a little less each time. Real strings lose their
        // highs sooner (High Decay: at 5 kHz), are stiff (Stiffness: the inharmonicity B in 1/10000, partial n sounds at
        // n f sqrt(1 + B n^2)), have no partials with a node where they are touched (Position), and move in two directions, or beside
        // a second and third string a hair out of tune: a fast fall first and a long rest.
        struct String
        {
            enum Pin : uint32_t { In, Frequency, NoteOn, NoteOff, Velocity, Decay, HighDecay, DecayFollow, Stiffness, Position, Release, Detune, Second, Tension, Variation, Level };
            static constexpr uint32_t kLength = 4096; // (12 Hz at 48 kHz)
            static constexpr uint32_t kSections = 8;  // allpasses of the stiffness
            struct Loop
            {
                std::array<float, kLength> Line{};
                std::array<float, kSections> Allpass{};
                float Low = 0.0f, Gain = 1.0f;
                float Turn = 0.9f, Keep = 0.0f, Hand = 0.5f, Delay = 100.0f, Now = 0.0f; // what a turn leaves, the loop's low pass, a turn when damped, the line
                float Stiff = 0.0f;
            };
            struct State
            {
                std::array<Loop, 3> Loops;
                std::array<float, kLength> Input{};
                uint32_t Write = 0, Count = 1;
                int32_t Setting = 1, KeyLaw = 0;
                float For = 0.0f; // the frequency the loops are tuned to
                float PickOffset = 0.0f;
                std::array<float, 3> Own{}; // cents each string is off by itself
                bool Held = false, Sounding = false;
                float Damped = 0.0f, Stretch = 0.0f, StretchFall = 0.0f, Power = 0.0f;
                float DcIn = 0.0f, DcOut = 0.0f;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Setting = std::clamp(setup.Int("Strings", 1), 1, 3);
                state.KeyLaw = setup.Int("Key Law", 0);
                state.Rng.Seed(SeedOf(setup));
                for (float& own : state.Own)
                    own = state.Rng.Bipolar();
            }

            static float LowPassGain(float keep, float omega) { return (1.0f - keep) / std::sqrt(1.0f - 2.0f * keep * std::cos(omega) + keep * keep); }
            static float AllpassDelay(float a, float omega) // of (a + z^-1) / (1 + a z^-1), in samples
            {
                const float s = std::sin(omega), c = std::cos(omega);
                return (std::atan2(s, a + c) - std::atan2(a * s, 1.0f + a * c)) / omega;
            }

            static void Tune(AudioNodeRun& run, State& state, float frequency)
            {
                const float rate = run.SampleRate();
                state.For = frequency;
                const float key = 69.0f + 12.0f * std::log2(frequency / 440.0f);
                // A piano has one, two, three strings to a note; the stiffness is lowest in the tenor, twice as much every 8 keys up.
                state.Count = static_cast<uint32_t>(state.Setting);
                if (state.KeyLaw == 1)
                    state.Count = std::min<uint32_t>(state.Count, key < 34.0f ? 1u : key < 45.0f ? 2u : 3u);
                const float stiffness = std::max(run.Float(Stiffness), 0.0f) * 1.0e-4f *
                                        (state.KeyLaw == 1 ? std::exp2(std::max(key - 60.0f, -20.0f) / 8.0f) + 0.6f * std::exp2((30.0f - key) / 9.0f) : 1.0f);
                const float follow = std::pow(261.6f / frequency, std::clamp(run.Float(DecayFollow), 0.0f, 2.0f));
                const float decay = std::max(run.Float(Decay) * follow, 0.03f);
                const float high = std::max(run.Float(HighDecay), 0.005f);
                const float cents = run.Float(Detune);
                const float vary = std::clamp(run.Float(Variation), 0.0f, 1.0f);
                for (uint32_t i = 0; i < state.Count; ++i)
                {
                    Loop& loop = state.Loops[i];
                    const float side = i == 0 ? 0.0f : i == 1 ? 1.0f : -0.7f;
                    loop.Gain = i == 0 ? 1.0f : std::clamp(run.Float(Second), 0.0f, 1.0f) * (i == 1 ? 1.0f : 0.8f);
                    const float f = frequency * std::exp2((side * cents + 0.6f * vary * state.Own[i]) / 1200.0f);
                    const float omega = kTwoPi * f / rate, period = rate / f;
                    // Its decay: 1 / T = a + b f^2 through the two times that are set. The one-pole low pass of the loop is fitted to it.
                    const float seconds = decay * (i == 0 ? 1.0f : 2.2f);
                    const float reference = std::clamp(3.0f * f, 5000.0f, rate * 0.4f);
                    const float at0 = std::exp(-6.9078f / (seconds * f));
                    const float highSeconds = std::min(high * (5000.0f / reference) * (5000.0f / reference), seconds);
                    const float at1 = std::exp(-6.9078f / (highSeconds * f)), omega1 = kTwoPi * reference / rate;
                    float from = 0.0f, to = 0.97f;
                    for (int step = 0; step < 24; ++step)
                    {
                        const float middle = 0.5f * (from + to);
                        (LowPassGain(middle, omega1) / LowPassGain(middle, omega) > at1 / at0 ? from : to) = middle;
                    }
                    // (the low pass takes nothing at 0 Hz: where making up its loss at the note would let the loop grow, it is held back)
                    const float room = 1.0f + at0 * (1.0f - std::cos(omega)) / std::max(1.0f - at0, 1.0e-6f);
                    loop.Keep = std::min(from, room - std::sqrt(room * room - 1.0f));
                    loop.Turn = std::min(at0 / LowPassGain(loop.Keep, omega), 0.99999f);
                    // (a piano's dampers need longer for the thick strings and leave the shortest ones alone)
                    const float release = std::max(run.Float(Release), 0.02f) * (state.KeyLaw == 1 ? key > 89.0f ? 1000.0f : std::exp2((60.0f - key) / 24.0f) : 1.0f);
                    loop.Hand = std::min(std::exp(-6.9078f / (release * f)), loop.Turn);
                    // The stiffness: allpasses that hold the low partials back against a high one, as much as partial k's shift asks.
                    const float k = std::max(std::min(std::floor(0.35f * rate / f), std::clamp(std::floor(4500.0f / f), 4.0f, 14.0f)), 2.0f);
                    const float early = period * (1.0f / std::sqrt(1.0f + stiffness) - 1.0f / std::sqrt(1.0f + stiffness * k * k));
                    float held = 0.0f;
                    loop.Stiff = 0.0f;
                    if (early > 0.002f)
                    {
                        float low = -0.985f, up = 0.0f;
                        for (int step = 0; step < 24; ++step)
                        {
                            const float a = 0.5f * (low + up);
                            const float slope = kSections * (AllpassDelay(a, omega) - AllpassDelay(a, std::min(omega * k, 3.0f)));
                            const bool tooLong = kSections * AllpassDelay(a, omega) > period * 0.7f;
                            (slope > early || tooLong ? low : up) = a;
                        }
                        loop.Stiff = up;
                    }
                    held = kSections * AllpassDelay(loop.Stiff, omega);
                    const float delayOfLow = std::atan2(loop.Keep * std::sin(omega), 1.0f - loop.Keep * std::cos(omega)) / omega;
                    loop.Delay = std::clamp(period - delayOfLow - held, 2.0f, static_cast<float>(kLength - 4));
                }
            }

            static void Process(AudioNodeRun& run, State& state)
            {
                float* out = run.AudioOut(0);
                const float rate = run.SampleRate();
                const float frequency = std::clamp(run.Float(Frequency) * run.VoicePitch(), 20.0f, rate * 0.12f);
                Event list[kMaxTriggersPerBlock * 2];
                const uint32_t count = MergeEvents(run.Trigger(NoteOn), run.Trigger(NoteOff), list);
                if (!state.Sounding && count == 0)
                {
                    std::fill(out, out + N, 0.0f);
                    return;
                }
                if (std::fabs(frequency - state.For) > 0.0001f * frequency)
                    Tune(run, state, frequency);
                const float* in = run.Audio(In);
                // A push of area 1 makes partials of amplitude 1. (A soundboard takes a piano's short strings better than the long ones: 3.6 dB an octave.)
                const float scale = 0.5f * rate / frequency * run.Float(Level) * (state.KeyLaw == 1 ? std::pow(frequency / 261.6f, 0.6f) : 1.0f);
                const float touch = std::clamp(run.Float(Position) * (1.0f + state.PickOffset), 0.01f, 0.5f) * rate / frequency;
                const uint32_t whole = static_cast<uint32_t>(touch);
                const float part = touch - static_cast<float>(whole);
                const float dampStep = 1.0f / (0.012f * rate); // (the damper or finger comes down in 12 ms)
                const float slide = 1.0f - std::exp(-1.0f / (0.004f * rate)); // (another note without a new touch: the finger slides, no click)
                float peak = 0.0f;
                uint32_t next = 0;
                for (uint32_t n = 0; n < N; ++n)
                {
                    while (next < count && list[next].Frame == n)
                    {
                        state.Held = list[next++].Kind == 0;
                        if (state.Held)
                        {
                            if (!state.Sounding)
                                for (Loop& loop : state.Loops)
                                    loop.Now = loop.Delay;
                            state.Sounding = true;
                            state.PickOffset = 0.2f * std::clamp(run.Float(Variation), 0.0f, 1.0f) * state.Rng.Bipolar();
                            const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                            state.Stretch = 1.0f - std::exp2(-run.Float(Tension) * velocity * velocity / 1200.0f);
                            state.StretchFall = DecayFactor(0.35f, rate);
                        }
                    }
                    state.Damped = state.Held ? 0.0f : std::min(state.Damped + dampStep, 1.0f);
                    state.Input[state.Write] = in[n];
                    const float x = in[n] - 0.92f * (state.Input[(state.Write + kLength - whole) % kLength] * (1.0f - part) +
                                                     state.Input[(state.Write + kLength - whole - 1) % kLength] * part);
                    float sum = 0.0f;
                    for (uint32_t i = 0; i < state.Count; ++i)
                    {
                        Loop& loop = state.Loops[i];
                        loop.Now += (loop.Delay - loop.Now) * slide;
                        const float delay = std::max(loop.Now * (1.0f - state.Stretch), 2.0f);
                        const uint32_t first = static_cast<uint32_t>(delay) - 1; // (third-order Lagrange between four samples)
                        const float d = delay - static_cast<float>(first);
                        const auto tap = [&](uint32_t back) { return loop.Line[(state.Write + kLength - back) % kLength]; };
                        float value = tap(first) * (-(d - 1.0f) * (d - 2.0f) * (d - 3.0f) / 6.0f) + tap(first + 1) * (d * (d - 2.0f) * (d - 3.0f) / 2.0f) +
                                      tap(first + 2) * (-d * (d - 1.0f) * (d - 3.0f) / 2.0f) + tap(first + 3) * (d * (d - 1.0f) * (d - 2.0f) / 6.0f);
                        for (float& memory : loop.Allpass)
                        {
                            const float passed = loop.Stiff * value + memory;
                            memory = value - loop.Stiff * passed;
                            value = passed;
                        }
                        loop.Low = value + (loop.Low - value) * loop.Keep;
                        value = loop.Low * (loop.Turn + (loop.Hand - loop.Turn) * state.Damped) + x * loop.Gain * scale;
                        loop.Line[state.Write] = value;
                        sum += value;
                    }
                    state.Write = (state.Write + 1) % kLength;
                    state.Stretch *= state.StretchFall;
                    const float blocked = sum - state.DcIn + 0.9985f * state.DcOut;
                    state.DcIn = sum;
                    state.DcOut = blocked;
                    out[n] = blocked;
                    peak = std::max(peak, std::fabs(blocked) + std::fabs(x) * scale);
                }
                state.Power = std::max(peak, state.Power * 0.8f); // (over some blocks: a low string's period is longer than one)
                if (state.Power < kSilent)
                {
                    state.Sounding = false;
                    run.TriggerOut(1).Add(N - 1);
                }
            }
        };

        // ---- Modal Resonator ---------------------------------------------------------------------------------------------------

        // A thing that rings at frequencies of its own when it is struck: skins, bars, wood. Each of its modes is a resonator; where it
        // is struck decides how much of each is heard (Position: 0 the middle, 1 the edge).
        struct ModalResonator
        {
            enum Pin : uint32_t { In, NoteOn, Frequency, Velocity, Decay, HighDamping, Position, Bend, Variation, Level };
            static constexpr uint32_t kModes = 14;
            struct Mode { float Ratio = 0.0f, Middle = 0.0f, Edge = 0.0f; };
            using Model = std::array<Mode, kModes>;
            struct State
            {
                int32_t Kind = 0;
                bool Sounding = false;
                float Sweep = 0.0f;
                std::array<float, kModes> Y1{}, Y2{}, Ratio{}, Gain{};
                Random Rng;
            };
            static const Model& ModelOf(int32_t index)
            {
                static const Model models[] = {
                    // A round skin (zeros of the Bessel functions): struck in its middle only the ring-shaped modes sound.
                    { Mode{ 1.0f, 1.0f, 0.3f }, { 1.593f, 0.1f, 0.7f }, { 2.135f, 0.06f, 0.75f }, { 2.295f, 0.8f, 0.35f }, { 2.653f, 0.04f, 0.6f }, { 2.917f, 0.06f, 0.55f },
                      { 3.155f, 0.03f, 0.5f }, { 3.5f, 0.05f, 0.45f }, { 3.598f, 0.5f, 0.3f }, { 4.06f, 0.03f, 0.4f }, { 4.23f, 0.04f, 0.35f }, { 4.6f, 0.03f, 0.3f },
                      { 4.9f, 0.3f, 0.25f }, { 5.54f, 0.03f, 0.2f } },
                    // A hand drum with a shell full of air: the skin's sideways modes are pulled near to whole numbers, as in a conga.
                    { Mode{ 1.0f, 1.0f, 0.8f }, { 1.51f, 0.15f, 0.55f }, { 1.99f, 0.2f, 0.6f }, { 2.44f, 0.1f, 0.5f }, { 2.72f, 0.4f, 0.3f }, { 2.9f, 0.08f, 0.45f },
                      { 3.37f, 0.06f, 0.38f }, { 3.85f, 0.05f, 0.33f }, { 4.12f, 0.25f, 0.2f }, { 4.4f, 0.04f, 0.28f }, { 5.1f, 0.04f, 0.24f }, { 5.9f, 0.03f, 0.2f },
                      { 6.8f, 0.03f, 0.16f }, { 7.7f, 0.02f, 0.12f } },
                    // A free bar of wood or metal.
                    { Mode{ 1.0f, 1.0f, 0.6f }, { 2.756f, 0.05f, 0.6f }, { 5.404f, 0.5f, 0.5f }, { 8.933f, 0.05f, 0.4f }, { 13.34f, 0.25f, 0.3f } },
                };
                return models[std::clamp<int32_t>(index, 0, static_cast<int32_t>(std::size(models)) - 1)];
            }
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Kind = setup.Int("Model", 0);
                state.Rng.Seed(SeedOf(setup));
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* out = run.AudioOut(0);
                const AudioTriggers& on = run.Trigger(NoteOn);
                if (!state.Sounding && !on.Any())
                {
                    std::fill(out, out + N, 0.0f);
                    return;
                }
                const float rate = run.SampleRate();
                if (on.Any())
                {
                    const Model& model = ModelOf(state.Kind);
                    const float vary = std::clamp(run.Float(Variation), 0.0f, 1.0f);
                    const float position = std::clamp(run.Float(Position) + 0.2f * vary * state.Rng.Bipolar(), 0.0f, 1.0f);
                    for (uint32_t i = 0; i < kModes; ++i)
                    {
                        state.Ratio[i] = model[i].Ratio * (1.0f + (i > 0 ? 0.004f * vary * state.Rng.Bipolar() : 0.0f));
                        state.Gain[i] = model[i].Middle + (model[i].Edge - model[i].Middle) * position;
                    }
                    const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                    state.Sweep = velocity * velocity;
                    state.Sounding = true;
                }
                const float* in = run.Audio(In);
                const float base = std::max(run.Float(Frequency) * run.VoicePitch(), 20.0f);
                const float decay = std::max(run.Float(Decay), 0.01f), high = run.Float(HighDamping), bend = run.Float(Bend), level = run.Float(Level);
                const float sweepFall = DecayFactor(0.25f, rate / static_cast<float>(kCoefficientStep));
                float peak = 0.0f;
                for (uint32_t start = 0; start < N; start += kCoefficientStep)
                {
                    const float pitch = base * SemitonesToRatio(bend * state.Sweep); // (a hard hit stretches the skin: higher at first)
                    state.Sweep *= sweepFall;
                    std::array<float, kCoefficientStep> sum{};
                    for (uint32_t i = 0; i < kModes; ++i)
                    {
                        const float f = pitch * state.Ratio[i];
                        if (state.Gain[i] <= 0.0f || f > rate * 0.45f || f <= 0.0f)
                            continue;
                        const float r = DecayFactor(decay * std::pow(state.Ratio[i], -high), rate);
                        const float omega = kTwoPi * f / rate;
                        const float a1 = 2.0f * r * std::cos(omega), a2 = r * r, drive = std::sin(omega) * state.Gain[i];
                        float y1 = state.Y1[i], y2 = state.Y2[i];
                        for (uint32_t n = 0; n < kCoefficientStep; ++n)
                        {
                            const float y = a1 * y1 - a2 * y2 + in[start + n] * drive;
                            y2 = y1;
                            y1 = y;
                            sum[n] += y;
                        }
                        state.Y1[i] = y1;
                        state.Y2[i] = y2;
                    }
                    for (uint32_t n = 0; n < kCoefficientStep; ++n)
                    {
                        out[start + n] = sum[n] * level;
                        peak = std::max(peak, std::max(std::fabs(sum[n] * level), std::fabs(in[start + n])));
                    }
                }
                float energy = 0.0f;
                for (uint32_t i = 0; i < kModes; ++i)
                    energy = std::max(energy, std::max(std::fabs(state.Y1[i]), std::fabs(state.Y2[i])));
                if (std::max(peak, energy * level) < kSilent)
                {
                    state.Sounding = false;
                    state.Y1 = {};
                    state.Y2 = {};
                    run.TriggerOut(1).Add(N - 1);
                }
            }
        };

        // ---- Body --------------------------------------------------------------------------------------------------------------

        // What a string moves and what is heard: the resonances of a box, a soundboard or a section of violins. A few known ones low
        // down, many small ones above (always the same, a body does not change), heard a little differently on the two sides.
        struct Body
        {
            enum Pin : uint32_t { InLeft, InRight, Amount, Size, Brightness };
            static constexpr uint32_t kKnown = 8, kSmall = 18;
            struct Known { float Hertz, Q, Gain; };
            struct Shape
            {
                std::array<Known, kKnown> Modes;
                float From, To, SmallGain, SmallQ; // the small ones: over which range, how strong, how sharp
                float Low, HillAt, HillDb, Top;    // what is not radiated below, a broad hill, where it falls off above
            };
            struct Resonance
            {
                Biquad Filter[2];
                float Gain[2] = {};
            };
            struct State
            {
                int32_t Kind = 0;
                std::array<Resonance, kKnown + kSmall> Resonances;
                Biquad Low[2], Hill[2], Top[2];
                float Size = -1.0f, Brightness = -1.0f;
                bool Resting[2] = { true, true };
            };
            static const Shape& ShapeOf(int32_t index)
            {
                static const Shape shapes[] = {
                    // Classical guitar: the air in the box, the top with the back, the top's next ones.
                    { { Known{ 102.0f, 16.0f, 1.1f }, { 204.0f, 18.0f, 1.0f }, { 272.0f, 20.0f, 0.45f }, { 390.0f, 22.0f, 0.5f }, { 510.0f, 24.0f, 0.4f }, { 615.0f, 24.0f, 0.35f }, { 770.0f, 26.0f, 0.3f }, { 990.0f, 26.0f, 0.25f } },
                      1100.0f, 5200.0f, 0.2f, 18.0f, 75.0f, 2300.0f, 1.5f, 6500.0f },
                    // A section of violins, violas and cellos: their air and body modes, and the hill of the bridge at 2 to 3 kHz.
                    { { Known{ 110.0f, 9.0f, 0.5f }, { 190.0f, 9.0f, 0.55f }, { 235.0f, 10.0f, 0.5f }, { 280.0f, 10.0f, 0.8f }, { 350.0f, 11.0f, 0.5f }, { 455.0f, 12.0f, 0.8f }, { 545.0f, 12.0f, 0.75f }, { 860.0f, 9.0f, 0.4f } },
                      900.0f, 5500.0f, 0.28f, 9.0f, 95.0f, 2500.0f, 4.0f, 6000.0f },
                    // An upright piano's soundboard: modes close together, weak below 70 Hz.
                    { { Known{ 62.0f, 10.0f, 0.4f }, { 96.0f, 12.0f, 0.6f }, { 134.0f, 13.0f, 0.55f }, { 181.0f, 14.0f, 0.5f }, { 238.0f, 14.0f, 0.45f }, { 305.0f, 15.0f, 0.4f }, { 392.0f, 15.0f, 0.38f }, { 488.0f, 16.0f, 0.35f } },
                      560.0f, 4200.0f, 0.22f, 14.0f, 70.0f, 1200.0f, 1.0f, 7000.0f },
                    // A drum's wooden shell.
                    { { Known{ 128.0f, 7.0f, 0.4f }, { 310.0f, 9.0f, 0.35f }, { 480.0f, 10.0f, 0.3f }, { 720.0f, 11.0f, 0.3f }, { 1050.0f, 12.0f, 0.25f }, { 1420.0f, 12.0f, 0.2f }, { 1900.0f, 12.0f, 0.16f }, { 2600.0f, 12.0f, 0.12f } },
                      1500.0f, 7000.0f, 0.12f, 10.0f, 45.0f, 900.0f, 1.0f, 9000.0f },
                };
                return shapes[std::clamp<int32_t>(index, 0, static_cast<int32_t>(std::size(shapes)) - 1)];
            }
            static void Init(State& state, AudioNodeSetup& setup) { state.Kind = setup.Int("Kind", 0); }
            static void Prepare(State& state, float size, float brightness, float rate)
            {
                const Shape& shape = ShapeOf(state.Kind);
                state.Size = size;
                state.Brightness = brightness;
                Random random;
                random.Seed(1973u + static_cast<uint32_t>(state.Kind) * 101u);
                const float down = 1.0f / std::clamp(size, 0.25f, 4.0f);
                for (uint32_t i = 0; i < kKnown + kSmall; ++i)
                {
                    Known mode{};
                    if (i < kKnown)
                        mode = shape.Modes[i];
                    else
                    {
                        const float at = (static_cast<float>(i - kKnown) + 0.8f * random.Unit()) / static_cast<float>(kSmall);
                        mode.Hertz = shape.From * std::pow(shape.To / shape.From, at);
                        mode.Q = shape.SmallQ * (0.7f + 0.6f * random.Unit());
                        mode.Gain = shape.SmallGain * (0.5f + random.Unit());
                        if (random.Unit() < 0.5f)
                            mode.Gain = -mode.Gain;
                    }
                    const float lean = (i < kKnown ? 0.2f : 0.7f) * random.Bipolar();
                    for (int side = 0; side < 2; ++side)
                    {
                        state.Resonances[i].Filter[side].Set(BiquadType::BandPass, std::min(mode.Hertz * down, rate * 0.4f), mode.Q, 0.0f, rate);
                        state.Resonances[i].Gain[side] = mode.Gain * (side == 0 ? 1.0f - lean : 1.0f + lean);
                    }
                }
                for (int side = 0; side < 2; ++side)
                {
                    state.Low[side].Set(BiquadType::HighPass, shape.Low * down, 0.7f, 0.0f, rate);
                    state.Hill[side].Set(BiquadType::Peak, shape.HillAt, 0.8f, shape.HillDb, rate);
                    state.Top[side].Set(BiquadType::LowPass, std::min(shape.Top * std::exp2(brightness * 2.0f - 1.0f), rate * 0.45f), 0.6f, 0.0f, rate);
                }
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                const float size = run.Float(Size), brightness = std::clamp(run.Float(Brightness), 0.0f, 1.0f);
                if (size != state.Size || brightness != state.Brightness)
                    Prepare(state, size, brightness, run.SampleRate());
                const float amount = std::clamp(run.Float(Amount), 0.0f, 1.0f);
                const float* inputs[2] = { run.Audio(InLeft), run.IsConnected(InRight) ? run.Audio(InRight) : run.Audio(InLeft) };
                for (uint32_t side = 0; side < 2; ++side)
                {
                    float* out = run.AudioOut(side);
                    const float* in = inputs[side];
                    const auto quiet = [](const float* x, float under) { return std::all_of(x, x + N, [under](float v) { return std::fabs(v) <= under; }); };
                    const bool still = quiet(in, 0.0f);
                    if (still && state.Resting[side]) // (a kit's bodies wait for their drum)
                    {
                        std::fill(out, out + N, 0.0f);
                        continue;
                    }
                    state.Resting[side] = false;
                    float low[N], sum[N] = {};
                    for (uint32_t n = 0; n < N; ++n)
                        low[n] = state.Low[side].Process(in[n]);
                    for (Resonance& resonance : state.Resonances)
                    {
                        const float gain = resonance.Gain[side];
                        for (uint32_t n = 0; n < N; ++n)
                            sum[n] += resonance.Filter[side].Process(low[n]) * gain;
                    }
                    for (uint32_t n = 0; n < N; ++n)
                        out[n] = state.Top[side].Process(state.Hill[side].Process(low[n] * (1.0f - 0.55f * amount) + sum[n] * amount * 1.6f));
                    if (still && quiet(out, 1.0e-7f))
                    {
                        state.Resting[side] = true;
                        const auto calm = [](Biquad& filter) { filter.Z1 = filter.Z2 = 0.0f; };
                        for (Resonance& resonance : state.Resonances)
                            calm(resonance.Filter[side]);
                        calm(state.Low[side]);
                        calm(state.Hill[side]);
                        calm(state.Top[side]);
                    }
                }
            }
        };

        // ---- Bowed Strings --------------------------------------------------------------------------------------------------------

        // A section of bowed strings. Under the bow a string moves as Helmholtz saw it: it sticks and slips once a period, at the bridge a
        // saw tooth with corners the bow's pressure sharpens. Every player has an own tuning that wanders, an own vibrato that begins
        // late, starts and stops a little apart from the others; no two periods are quite equal, and the bow is heard, most where it slips.
        struct BowedStrings
        {
            enum Pin : uint32_t { Frequency, NoteOn, NoteOff, Velocity, Pressure, BowPosition, BowNoise, Attack, Release, Swell, Detune, VibratoRate, VibratoDepth, VibratoDelay, Glide, Spread, Level };
            static constexpr uint32_t kPlayers = 8;
            struct Player
            {
                float Phase = 0.0f, Period = 1.0f, Offset = 0.0f, Drift = 0.0f, DriftTo = 0.0f, Late = 0.0f, Speed = 1.0f, Vibrato = 0.0f, Rate = 1.0f;
                float Low1 = 0.0f, Low2 = 0.0f, NoiseLow = 0.0f, Envelope = 0.0f, Left = 0.7f, Right = 0.7f;
            };
            struct State
            {
                std::array<Player, kPlayers> Players;
                uint32_t Count = 6;
                bool Held = false, Sounding = false;
                float Time = 0.0f, Pitch = 0.0f, Target = 0.0f, Change = 0.0f, Off = 0.0f;
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Count = static_cast<uint32_t>(std::clamp(setup.Int("Players", 6), 1, static_cast<int32_t>(kPlayers)));
                state.Rng.Seed(SeedOf(setup));
            }
            static void Begin(AudioNodeRun& run, State& state, float target)
            {
                const bool resting = !state.Sounding;
                state.Sounding = true;
                state.Time = 0.0f;
                state.Pitch = state.Target = target;
                const float spread = std::clamp(run.Float(Spread), 0.0f, 1.0f) * 0.85f;
                for (uint32_t p = 0; p < state.Count; ++p)
                {
                    Player& player = state.Players[p];
                    const float place = state.Count > 1 ? 2.0f * static_cast<float>(p) / static_cast<float>(state.Count - 1) - 1.0f : 0.0f;
                    const float angle = (place * spread + 1.0f) * kPi / 4.0f;
                    player.Left = std::cos(angle);
                    player.Right = std::sin(angle);
                    if (resting)
                        player.Phase = state.Rng.Unit();
                    player.Offset = run.Float(Detune) * state.Rng.Bipolar();
                    player.Late = state.Count > 1 ? 0.045f * state.Rng.Unit() : 0.0f;
                    player.Speed = 0.8f + 0.45f * state.Rng.Unit();
                    player.Vibrato = state.Rng.Unit();
                    player.Rate = 0.9f + 0.2f * state.Rng.Unit();
                }
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                Event list[kMaxTriggersPerBlock * 2];
                const uint32_t count = MergeEvents(run.Trigger(NoteOn), run.Trigger(NoteOff), list);
                std::fill(left, left + N, 0.0f);
                std::fill(right, right + N, 0.0f);
                if (!state.Sounding && count == 0)
                    return;
                const float rate = run.SampleRate(), step = static_cast<float>(kCoefficientStep) / rate;
                const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                const float target = std::log2(std::clamp(run.Float(Frequency) * run.VoicePitch(), 20.0f, rate * 0.2f));
                const float pressure = std::clamp(run.Float(Pressure), 0.0f, 1.0f), position = std::clamp(run.Float(BowPosition), 0.02f, 0.4f);
                const float attack = std::max(run.Float(Attack), 0.005f) * (1.35f - 0.7f * velocity), release = std::max(run.Float(Release), 0.03f);
                const float glide = 1.0f - std::exp(-step / std::max(run.Float(Glide) * 0.35f, 0.001f));
                const float noise = run.Float(BowNoise), swell = std::clamp(run.Float(Swell), 0.0f, 1.0f);
                const float level = run.Float(Level) * std::pow(velocity, 1.2f) / std::sqrt(static_cast<float>(state.Count)) * 1.6f;
                uint32_t next = 0;
                for (uint32_t start = 0; start < N; start += kCoefficientStep)
                {
                    while (next < count && list[next].Frame < start + kCoefficientStep)
                    {
                        state.Held = list[next++].Kind == 0;
                        state.Off = 0.0f;
                        if (state.Held)
                            Begin(run, state, target);
                    }
                    if (!state.Sounding)
                        continue;
                    // A slide to another note of a phrase: the finger moves, the bow goes on a little lighter meanwhile.
                    if (std::fabs(target - state.Target) > 0.02f)
                        state.Change = 1.0f;
                    state.Target = target;
                    state.Pitch += (target - state.Pitch) * glide;
                    state.Change *= std::exp(-step / 0.05f);
                    state.Time += step;
                    if (!state.Held)
                        state.Off += step;
                    const float depth = run.Float(VibratoDepth) * std::clamp((state.Time - run.Float(VibratoDelay)) / 0.5f, 0.0f, 1.0f);
                    const float rise = 1.0f - swell * 0.55f * std::exp(-state.Time / 0.7f);
                    float loudest = 0.0f;
                    for (uint32_t p = 0; p < state.Count; ++p)
                    {
                        Player& player = state.Players[p];
                        const float since = state.Time - player.Late;
                        const float before = player.Envelope;
                        if (state.Held)
                        {
                            const float reached = since > 0.0f ? (1.0f - 0.18f * state.Change) * rise : 0.0f;
                            player.Envelope += (reached - player.Envelope) * (1.0f - std::exp(-step / (attack * player.Speed * 0.45f)));
                        }
                        else if (state.Off > player.Late * 0.6f)
                            player.Envelope *= std::exp(-6.9078f * step / (release * player.Speed));
                        loudest = std::max(loudest, player.Envelope);
                        if (state.Rng.Unit() < step * 3.0f)
                            player.DriftTo = 4.0f * state.Rng.Bipolar();
                        player.Drift += (player.DriftTo - player.Drift) * std::min(step * 4.0f, 1.0f);
                        player.Vibrato = Wrap(player.Vibrato + run.Float(VibratoRate) * player.Rate * step);
                        const float catching = std::exp(-std::max(since, 0.0f) / 0.05f); // (the bow has not yet caught the string)
                        const float cents = player.Offset + player.Drift + depth * std::sin(kTwoPi * player.Vibrato) - 14.0f * catching;
                        const float dt = std::min(std::exp2(state.Pitch + cents / 1200.0f) / rate, 0.24f);
                        const float drive = std::clamp(player.Envelope, 0.0f, 1.2f) * (0.45f + 0.75f * velocity);
                        const float corner = std::min((700.0f + 6500.0f * pressure * drive) * (1.0f - 0.35f * catching), rate * 0.4f);
                        const float open = 1.0f - std::exp(-kTwoPi * corner / rate), open2 = std::min(open * 2.2f, 1.0f);
                        const float hiss = noise * (0.35f + 2.2f * catching), envelopeStep = (player.Envelope - before) / static_cast<float>(kCoefficientStep);
                        float envelope = before;
                        for (uint32_t n = start; n < start + kCoefficientStep; ++n)
                        {
                            const float dtp = dt * player.Period;
                            const float other = Wrap(player.Phase + position);
                            const float wave = (2.0f * player.Phase - 1.0f - PolyBlep(player.Phase, dtp)) - 0.35f * (2.0f * other - 1.0f - PolyBlep(other, dtp));
                            const float grain = state.Rng.Bipolar() * hiss * (player.Phase < 0.16f ? 2.2f : 0.7f);
                            player.NoiseLow += (grain - player.NoiseLow) * 0.09f; // (what is below 700 Hz is taken off)
                            player.Low1 += (wave * 0.6f + grain - player.NoiseLow - player.Low1) * open;
                            player.Low2 += (player.Low1 - player.Low2) * open2;
                            player.Phase += dtp;
                            if (player.Phase >= 1.0f)
                            {
                                player.Phase -= 1.0f;
                                player.Period = 1.0f + (0.0022f + 0.012f * catching) * state.Rng.Bipolar();
                            }
                            envelope += envelopeStep;
                            left[n] += player.Low2 * envelope * player.Left * level;
                            right[n] += player.Low2 * envelope * player.Right * level;
                        }
                    }
                    if (!state.Held && loudest < 0.0006f)
                    {
                        state.Sounding = false;
                        for (Player& player : state.Players)
                            player.Envelope = 0.0f;
                        run.TriggerOut(2).Add(start + kCoefficientStep - 1);
                    }
                }
            }
        };

        // ---- Shaker ----------------------------------------------------------------------------------------------------------------

        // Beads in a gourd (Perry Cook's PhISEM): a shake gives them energy, they hit the shell at random moments, softer and softer; every
        // hit rings the shell for an instant.
        struct Shaker
        {
            enum Pin : uint32_t { Trigger, Velocity, Beads, Tone, Resonance, Decay, Level };
            struct State
            {
                bool Sounding = false;
                float Energy = 0.0f, Push = 0.0f, Hit = 0.0f;
                Biquad Shell[2];
                Random Rng;
            };
            static void Init(State& state, AudioNodeSetup& setup) { state.Rng.Seed(SeedOf(setup)); }
            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                const AudioTriggers& on = run.Trigger(Trigger);
                if (!state.Sounding && !on.Any())
                {
                    std::fill(left, left + N, 0.0f);
                    std::fill(right, right + N, 0.0f);
                    return;
                }
                const float rate = run.SampleRate();
                if (on.Any())
                {
                    const float velocity = std::clamp(run.Float(Velocity), 0.0f, 1.0f);
                    state.Sounding = true;
                    state.Push = std::pow(velocity, 1.2f);
                    const float tone = std::clamp(run.Float(Tone) * (0.85f + 0.25f * velocity) * (1.0f + 0.04f * state.Rng.Bipolar()), 200.0f, rate * 0.35f);
                    state.Shell[0].Set(BiquadType::BandPass, tone, run.Float(Resonance), 0.0f, rate);
                    state.Shell[1].Set(BiquadType::BandPass, tone * 1.13f, run.Float(Resonance), 0.0f, rate);
                }
                const float pushFall = DecayFactor(0.05f, rate), fall = DecayFactor(run.Float(Decay), rate), hitFall = DecayFactor(0.004f, rate);
                const float chance = std::clamp(run.Float(Beads), 1.0f, 200.0f) * 60.0f / rate, level = run.Float(Level);
                for (uint32_t n = 0; n < N; ++n)
                {
                    state.Energy += state.Push * (1.0f - pushFall) * 1.6f; // (the shake itself takes some hundredths of a second)
                    state.Push *= pushFall;
                    state.Energy *= fall;
                    if (state.Rng.Unit() < chance)
                        state.Hit += state.Energy * (0.3f + 0.7f * state.Rng.Unit());
                    const float grain = state.Hit * state.Rng.Bipolar();
                    state.Hit *= hitFall;
                    left[n] = state.Shell[0].Process(grain) * level;
                    right[n] = state.Shell[1].Process(grain) * level;
                }
                if (state.Energy + state.Push + state.Hit < kSilent)
                {
                    state.Sounding = false;
                    run.TriggerOut(2).Add(N - 1);
                }
            }
        };

        // Lets a note through when its key is in a range: the pieces of a kit.
        struct KeyTrigger
        {
            struct State { int32_t Low = 0, High = 127; };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                state.Low = setup.Int("Low Key", 0);
                state.High = setup.Int("High Key", 127);
            }
            static void Process(AudioNodeRun& run, State& state)
            {
                const int32_t key = static_cast<int32_t>(std::lround(69.0f + 12.0f * std::log2(std::max(run.Float(1), 1.0f) / 440.0f)));
                if (key >= state.Low && key <= state.High)
                    run.TriggerOut(0) = run.Trigger(0);
            }
        };
    }

    void RegisterPhysicalNodeTypes()
    {
        {
            NodeTypeDesc desc = Desc("Exciter", "Physical", { T("Trigger"), F("Frequency", 220.0f), F("Velocity", 0.8f, 0.0f, 1.0f), F("Contact Time", 2.0f, 0.1f, 20.0f),
                F("Sensitivity", 1.0f, 0.0f, 3.0f), F("Key Follow", 0.3f, 0.0f, 1.5f), F("Noise", 0.1f, 0.0f, 2.0f), F("Noise Tone", 1500.0f, 60.0f, 12000.0f),
                F("Noise Time", 0.03f, 0.002f, 0.5f), F("Variation", 0.5f, 0.0f, 1.0f), F("Level", 1.0f, 0.0f, 4.0f) }, { { "Out", "Audio" }, { "Contact", "Audio" } });
            Option(desc, "Kind", { "Strike", "Pluck" });
            Property(desc, "Seed", int32_t(-1));
            Register<Exciter>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("String", "Physical", { A("In"), F("Frequency", 220.0f), T("Note On"), T("Note Off"), F("Velocity", 0.8f, 0.0f, 1.0f), F("Decay", 5.0f, 0.05f, 40.0f),
                F("High Decay", 0.3f, 0.005f, 4.0f), F("Decay Follow", 0.5f, 0.0f, 2.0f), F("Stiffness", 1.0f, 0.0f, 60.0f), F("Position", 0.2f, 0.01f, 0.5f), F("Release", 0.15f, 0.02f, 20.0f),
                F("Detune", 0.6f, 0.0f, 10.0f), F("Second", 0.35f, 0.0f, 1.0f), F("Tension", 0.0f, 0.0f, 60.0f), F("Variation", 0.5f, 0.0f, 1.0f), F("Level", 0.5f, 0.0f, 2.0f) },
                { { "Out", "Audio" }, { "On Done", "Trigger" } });
            Property(desc, "Strings", int32_t(2));
            desc.PropertyRanges["Strings"] = { 1.0f, 3.0f };
            Option(desc, "Key Law", { "None", "Piano" });
            Property(desc, "Seed", int32_t(-1));
            Register<String>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Modal Resonator", "Physical", { A("In"), T("Note On"), F("Frequency", 180.0f), F("Velocity", 0.8f, 0.0f, 1.0f), F("Decay", 0.5f, 0.01f, 20.0f),
                F("High Damping", 1.0f, 0.0f, 3.0f), F("Position", 0.5f, 0.0f, 1.0f), F("Bend", 0.0f, 0.0f, 12.0f), F("Variation", 0.5f, 0.0f, 1.0f), F("Level", 0.5f, 0.0f, 4.0f) },
                { { "Out", "Audio" }, { "On Done", "Trigger" } });
            Option(desc, "Model", { "Skin", "Hand Drum", "Bar" });
            Property(desc, "Seed", int32_t(-1));
            Register<ModalResonator>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Body", "Physical", { A("In Left"), A("In Right"), F("Amount", 0.6f, 0.0f, 1.0f), F("Size", 1.0f, 0.25f, 4.0f), F("Brightness", 0.5f, 0.0f, 1.0f) },
                { { "Out Left", "Audio" }, { "Out Right", "Audio" } });
            Option(desc, "Kind", { "Classical Guitar", "String Section", "Piano Soundboard", "Drum Shell" });
            Register<Body>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Bowed Strings", "Physical", { F("Frequency", 440.0f), T("Note On"), T("Note Off"), F("Velocity", 0.8f, 0.0f, 1.0f), F("Pressure", 0.5f, 0.0f, 1.0f),
                F("Bow Position", 0.12f, 0.02f, 0.4f), F("Bow Noise", 0.08f, 0.0f, 1.0f), F("Attack", 0.18f, 0.005f, 3.0f), F("Release", 0.5f, 0.03f, 6.0f), F("Swell", 0.4f, 0.0f, 1.0f),
                F("Detune", 6.0f, 0.0f, 40.0f), F("Vibrato Rate", 5.4f, 0.0f, 10.0f), F("Vibrato Depth", 14.0f, 0.0f, 80.0f), F("Vibrato Delay", 0.35f, 0.0f, 3.0f), F("Glide", 0.07f, 0.0f, 1.0f),
                F("Spread", 0.8f, 0.0f, 1.0f), F("Level", 0.4f, 0.0f, 2.0f) }, { { "Out Left", "Audio" }, { "Out Right", "Audio" }, { "On Done", "Trigger" } });
            Property(desc, "Players", int32_t(6));
            desc.PropertyRanges["Players"] = { 1.0f, 8.0f };
            Property(desc, "Seed", int32_t(-1));
            Register<BowedStrings>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Shaker", "Physical", { T("Trigger"), F("Velocity", 0.8f, 0.0f, 1.0f), F("Beads", 40.0f, 1.0f, 200.0f), F("Tone", 6200.0f, 200.0f, 14000.0f),
                F("Resonance", 1.6f, 0.3f, 20.0f), F("Decay", 0.12f, 0.02f, 2.0f), F("Level", 0.5f, 0.0f, 4.0f) }, { { "Out Left", "Audio" }, { "Out Right", "Audio" }, { "On Done", "Trigger" } });
            Property(desc, "Seed", int32_t(-1));
            Register<Shaker>(std::move(desc));
        }
        {
            NodeTypeDesc desc = Desc("Key Trigger", "Physical", { T("Trigger"), F("Frequency", 440.0f) }, { { "Out", "Trigger" } });
            Property(desc, "Low Key", int32_t(0));
            Property(desc, "High Key", int32_t(127));
            Register<KeyTrigger>(std::move(desc));
        }
    }
}
