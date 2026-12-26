// Songs played by audio-graph instruments (see NoxAudio/Music.h): built-in instruments, the offline renderer (one graph instance
// per note), Standard MIDI file import (TinyMidiLoader, zlib licence, src/ThirdParty/tml.h), WAV writing and the test songs.

#include "NoxAudio/Music.h"
#include "NaturalInstruments.h"

#include "NoxAudio/AudioAnalysis.h"
#include "NoxAudio/AudioDSP.h"
#include "NoxAudio/AudioEffects.h"
#include "NoxAudio/AudioGraph.h"
#include "NoxAudio/InstrumentLibrary.h"
#include "NoxAudio/NodeGraphTypes.h"
#include "MixInternal.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <fstream>
#include <future>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <thread>
#include <unordered_set>
#include <utility>

#define TML_IMPLEMENTATION
#define TML_NO_STDIO
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "ThirdParty/tml.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace NoxAudio
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;

        // The instruments that are one voice node each (SynthNodes.cpp) with its settings. Their Level makes a note at velocity 0.8
        // about as loud on every one of them (measured by the tests).
        struct VoiceInstrument
        {
            const char* Name;
            const char* Node;
            std::vector<std::pair<const char*, NodeGraphValue>> Properties;
        };
        const std::vector<VoiceInstrument>& VoiceInstruments()
        {
            constexpr int32_t kSaw = 0, kSquare = 1, kTriangle = 2, kSine = 3; // Synth Voice's Waveform
            static const std::vector<VoiceInstrument> instruments = {
                { "Piano", "Struck Voice", { { "Level", 0.98f }, { "Model", int32_t(0) }, { "Brightness", 0.5f }, { "Damping", 0.35f } } },
                { "Felt Piano", "Struck Voice", { { "Level", 0.85f }, { "Model", int32_t(0) }, { "Brightness", 0.1f }, { "Damping", 0.5f }, { "Decay Scale", 0.7f } } },
                { "Electric Piano", "FM Voice", { { "Level", 0.3f }, { "Ratio", 1.0f }, { "Index", 1.1f }, { "Index Decay", 1.6f }, { "Index Sustain", 0.25f }, { "Ratio 2", 14.0f },
                    { "Index 2", 0.35f }, { "Level 2", 0.16f }, { "Decay 2", 0.35f }, { "Decay", 6.0f }, { "Release", 0.35f }, { "Tremolo Depth", 0.22f } } },
                { "Marimba", "Struck Voice", { { "Level", 0.57f }, { "Model", int32_t(1) }, { "Damping", 10.0f } } },
                { "Vibraphone", "Struck Voice", { { "Level", 0.45f }, { "Model", int32_t(2) }, { "Damping", 0.8f } } },
                { "Glockenspiel", "Struck Voice", { { "Level", 0.53f }, { "Model", int32_t(3) }, { "Damping", 10.0f } } },
                { "Music Box", "Struck Voice", { { "Level", 0.52f }, { "Model", int32_t(4) }, { "Damping", 10.0f } } },
                { "Kalimba", "Struck Voice", { { "Level", 0.56f }, { "Model", int32_t(5) }, { "Damping", 10.0f } } },
                { "Tubular Bells", "Struck Voice", { { "Level", 0.44f }, { "Model", int32_t(6) }, { "Damping", 10.0f } } },
                { "Steel Drum", "Struck Voice", { { "Model", int32_t(7) }, { "Damping", 0.6f } } },
                { "Nylon Guitar", "Plucked String", { { "Level", 0.97f }, { "Brightness", 0.3f }, { "Decay", 3.2f }, { "Pick Position", 0.24f }, { "Body", 0.7f } } },
                { "Steel Guitar", "Plucked String", { { "Level", 0.85f }, { "Brightness", 0.7f }, { "Decay", 5.0f }, { "Pick Position", 0.13f }, { "Body", 0.45f } } },
                { "Harp", "Plucked String", { { "Level", 0.8f }, { "Brightness", 0.45f }, { "Decay", 5.0f }, { "Pick Position", 0.42f }, { "Body", 0.35f }, { "Damping", 2.5f } } },
                { "Pizzicato", "Plucked String", { { "Level", 1.0f }, { "Brightness", 0.2f }, { "Decay", 0.75f }, { "Pick Position", 0.2f }, { "Body", 0.9f }, { "Damping", 0.3f } } },
                { "Banjo", "Plucked String", { { "Level", 0.86f }, { "Brightness", 0.85f }, { "Decay", 1.3f }, { "Pick Position", 0.08f }, { "Body", 0.15f } } },
                { "Electric Bass", "Plucked String", { { "Brightness", 0.32f }, { "Decay", 5.0f }, { "Pick Position", 0.16f }, { "Body", 0.25f }, { "Damping", 0.12f } } },
                { "Synth Bass", "Synth Voice", { { "Level", 0.28f }, { "Waveform", kSaw }, { "Unison", int32_t(2) }, { "Detune", 6.0f }, { "Spread", 0.15f }, { "Sub", 0.55f }, { "Drive", 0.35f },
                    { "Cutoff", 180.0f }, { "Resonance", 0.3f }, { "Filter Envelope", 2.6f }, { "Filter Decay", 0.45f }, { "Filter Sustain", 0.15f }, { "Decay", 1.5f },
                    { "Sustain", 0.75f }, { "Release", 0.12f } } },
                { "Square Bass", "Synth Voice", { { "Level", 0.26f }, { "Waveform", kSquare }, { "Sub", 0.4f }, { "Cutoff", 320.0f }, { "Resonance", 0.2f }, { "Filter Envelope", 1.8f },
                    { "Filter Decay", 0.3f }, { "Filter Sustain", 0.2f }, { "Decay", 0.8f }, { "Sustain", 0.6f }, { "Release", 0.1f } } },
                { "Sub Bass", "Synth Voice", { { "Waveform", kSine }, { "Drive", 0.25f }, { "Cutoff", 900.0f }, { "Filter Envelope", 0.0f }, { "Resonance", 0.0f },
                    { "Attack", 0.008f }, { "Sustain", 0.9f }, { "Release", 0.15f } } },
                { "Synth Lead", "Synth Voice", { { "Level", 0.255f }, { "Waveform", kSaw }, { "Unison", int32_t(3) }, { "Detune", 9.0f }, { "Spread", 0.5f }, { "Cutoff", 1500.0f }, { "Resonance", 0.25f },
                    { "Filter Envelope", 1.6f }, { "Filter Decay", 0.6f }, { "Filter Sustain", 0.5f }, { "Attack", 0.008f }, { "Sustain", 0.85f }, { "Release", 0.25f },
                    { "Vibrato Depth", 18.0f }, { "Vibrato Delay", 0.25f }, { "Glide", 0.05f } } },
                { "Soft Lead", "Synth Voice", { { "Level", 0.27f }, { "Waveform", kTriangle }, { "Unison", int32_t(2) }, { "Detune", 5.0f }, { "Spread", 0.3f }, { "Noise", 0.015f }, { "Cutoff", 2400.0f },
                    { "Filter Envelope", 0.6f }, { "Attack", 0.03f }, { "Sustain", 0.85f }, { "Release", 0.3f }, { "Vibrato Depth", 14.0f }, { "Vibrato Delay", 0.35f }, { "Glide", 0.06f } } },
                { "Synth Pluck", "Synth Voice", { { "Level", 0.365f }, { "Waveform", kSaw }, { "Unison", int32_t(3) }, { "Detune", 8.0f }, { "Spread", 0.6f }, { "Cutoff", 350.0f }, { "Resonance", 0.25f },
                    { "Filter Envelope", 3.4f }, { "Filter Decay", 0.35f }, { "Filter Sustain", 0.0f }, { "Decay", 0.9f }, { "Sustain", 0.0f }, { "Release", 0.35f } } },
                { "Square Pluck", "Synth Voice", { { "Level", 0.34f }, { "Waveform", kSquare }, { "Pulse Width", 0.35f }, { "Cutoff", 700.0f }, { "Filter Envelope", 2.4f }, { "Filter Decay", 0.25f },
                    { "Filter Sustain", 0.0f }, { "Decay", 0.7f }, { "Sustain", 0.0f }, { "Release", 0.25f } } },
                { "Strings", "Synth Voice", { { "Level", 0.25f }, { "Waveform", kSaw }, { "Unison", int32_t(7) }, { "Detune", 14.0f }, { "Spread", 0.9f }, { "Cutoff", 1900.0f }, { "Resonance", 0.05f },
                    { "Filter Envelope", 0.8f }, { "Filter Attack", 0.4f }, { "Filter Sustain", 0.8f }, { "Attack", 0.35f }, { "Sustain", 0.9f }, { "Release", 1.4f },
                    { "Vibrato Depth", 7.0f }, { "Vibrato Rate", 4.6f } } },
                { "Warm Pad", "Synth Voice", { { "Level", 0.43f }, { "Waveform", kSaw }, { "Unison", int32_t(5) }, { "Detune", 11.0f }, { "Spread", 1.0f }, { "Sub", 0.25f }, { "Cutoff", 520.0f },
                    { "Resonance", 0.1f }, { "Filter Envelope", 1.3f }, { "Filter Attack", 1.2f }, { "Filter Decay", 4.0f }, { "Filter Sustain", 0.6f }, { "Attack", 0.9f },
                    { "Sustain", 0.9f }, { "Release", 2.6f } } },
                { "Dark Pad", "Synth Voice", { { "Level", 0.53f }, { "Waveform", kSquare }, { "Unison", int32_t(5) }, { "Detune", 17.0f }, { "Spread", 1.0f }, { "Pulse Motion", 0.7f }, { "Sub", 0.4f },
                    { "Noise", 0.03f }, { "Cutoff", 260.0f }, { "Resonance", 0.3f }, { "Filter Envelope", 1.1f }, { "Filter Attack", 2.5f }, { "Filter Decay", 5.0f },
                    { "Filter Sustain", 0.4f }, { "Attack", 1.4f }, { "Sustain", 0.9f }, { "Release", 3.0f } } },
                { "Synth Brass", "Synth Voice", { { "Level", 0.24f }, { "Waveform", kSaw }, { "Unison", int32_t(4) }, { "Detune", 9.0f }, { "Spread", 0.5f }, { "Cutoff", 420.0f }, { "Resonance", 0.12f },
                    { "Filter Envelope", 2.7f }, { "Filter Attack", 0.07f }, { "Filter Decay", 1.2f }, { "Filter Sustain", 0.5f }, { "Attack", 0.03f }, { "Sustain", 0.85f },
                    { "Release", 0.3f } } },
                { "Organ", "FM Voice", { { "Level", 0.18f }, { "Ratio", 2.0f }, { "Index", 0.9f }, { "Index Sustain", 1.0f }, { "Carrier 2", 3.0f }, { "Ratio 2", 1.0f }, { "Index 2", 0.4f },
                    { "Level 2", 0.35f }, { "Decay 2", 60.0f }, { "Attack", 0.02f }, { "Sustain", 1.0f }, { "Release", 0.12f }, { "Tremolo Rate", 5.6f }, { "Tremolo Depth", 0.06f } } },
                { "FM Bass", "FM Voice", { { "Ratio", 1.0f }, { "Index", 2.4f }, { "Index Decay", 0.45f }, { "Index Sustain", 0.12f }, { "Carrier 2", 0.5f }, { "Ratio 2", 1.0f },
                    { "Index 2", 0.3f }, { "Level 2", 0.5f }, { "Decay 2", 1.6f }, { "Decay", 2.5f }, { "Sustain", 0.3f }, { "Release", 0.12f } } },
                { "FM Bell", "FM Voice", { { "Level", 0.2f }, { "Ratio", 3.5f }, { "Index", 1.7f }, { "Index Decay", 2.2f }, { "Index Sustain", 0.0f }, { "Carrier 2", 2.0f }, { "Ratio 2", 1.41f },
                    { "Index 2", 1.2f }, { "Level 2", 0.4f }, { "Decay 2", 1.6f }, { "Decay", 5.0f }, { "Release", 3.0f } } },
                { "Studio Kit", "Drum Voice", { { "Kit", int32_t(0) } } },
                { "Electronic Kit", "Drum Voice", { { "Level", 0.56f }, { "Kit", int32_t(1) } } },
                { "Hand Drums", "Drum Voice", { { "Level", 1.0f }, { "Kit", int32_t(2) } } },
            };
            return instruments;
        }

        // ---- Building instrument graphs ---------------------------------------------------------------------------------------

        struct GraphBuilder
        {
            NodeGraph Graph = CreateEmptyAudioGraph();

            uint32_t Node(const char* type, std::initializer_list<std::pair<const char*, NodeGraphValue>> properties = {})
            {
                GraphNode node;
                node.Id = Graph.NextNodeId++;
                node.TypeName = type;
                for (const auto& [name, value] : properties)
                    node.Properties[name] = value;
                Graph.Nodes.push_back(std::move(node));
                return Graph.Nodes.back().Id;
            }
            void Link(uint32_t from, uint32_t fromPin, uint32_t to, uint32_t toPin)
            {
                GraphLink link;
                link.FromNode = from;
                link.FromPin = fromPin;
                link.ToNode = to;
                link.ToPin = toPin;
                Graph.Links.push_back(std::move(link));
            }
            // A graph parameter and the Get node that reads it (its output is pin 0).
            uint32_t Parameter(const char* name, bool trigger, float value = 0.0f)
            {
                GraphParameter parameter;
                parameter.Name = name;
                parameter.DefaultValue = value;
                parameter.IsTrigger = trigger;
                Graph.Parameters.push_back(parameter);
                return Node(trigger ? "Get Trigger" : "Get Float", { { kParameterReferenceProperty, std::string(name) } });
            }
            void ToOutput(uint32_t node, uint32_t pin, uint32_t finished = 0, uint32_t finishedPin = 0)
            {
                Link(node, pin, Graph.OutputNode, 0);
                Link(node, pin, Graph.OutputNode, 1);
                if (finished)
                    Link(finished, finishedPin, Graph.OutputNode, 2);
            }
        };

        // Node pins (AudioGraphNodes.cpp): Oscillator in Enabled 0, Frequency 1, Pulse Width 2, Phase Reset 3, out Out 0;
        // ADSR Envelope in Attack 0, Release 1, Attack Time 2, Decay Time 3, Sustain Level 4, Release Time 5, out Out 0, Value 1,
        // On Done 2; AD Envelope in Trigger 0, Attack 1, Decay 2, out Out 0, Value 1, On Done 2; Multiply (Audio) / Add (Audio)
        // in A 0, B 1; Gain in In 0, Gain 1; Map Range in Value 0 ...; One-Pole High Pass in In 0, Frequency 1;
        // Flute in Frequency 0, Note On 1, Note Off 2, Velocity 3, out Out 0, On Done 1.
        enum Waveform : int32_t { Sine = 0, Saw = 1, Square = 2, Triangle = 3 };

        // Oscillator -> ADSR Envelope -> Velocity -> level: a chip voice.
        void ChipSynth(GraphBuilder& b, int32_t waveform, float pulseWidth, float level, float attack, float decay, float sustain, float release)
        {
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 440.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            const uint32_t noteOff = b.Parameter(kInstrumentNoteOff, true);
            const uint32_t oscillator = b.Node("Oscillator", { { "Waveform", waveform }, { "Pulse Width", pulseWidth } });
            const uint32_t envelope = b.Node("ADSR Envelope", { { "Attack Time", attack }, { "Decay Time", decay }, { "Sustain Level", sustain },
                                                                { "Release Time", release } });
            const uint32_t shaped = b.Node("Multiply (Audio)");
            const uint32_t loudness = b.Node("Gain");
            const uint32_t output = b.Node("Gain", { { "Gain", level } });
            b.Link(frequency, 0, oscillator, 1);
            b.Link(noteOn, 0, envelope, 0);
            b.Link(noteOff, 0, envelope, 1);
            b.Link(oscillator, 0, shaped, 0);
            b.Link(envelope, 0, shaped, 1);
            b.Link(shaped, 0, loudness, 0);
            b.Link(velocity, 0, loudness, 1);
            b.Link(loudness, 0, output, 0);
            b.ToOutput(output, 0, envelope, 2);
        }

        // A drum: `source` (already built) shaped by an AD Envelope started by Note On, Velocity, level.
        void ChipDrum(GraphBuilder& b, uint32_t source, uint32_t noteOn, uint32_t velocity, float decay, float level)
        {
            const uint32_t envelope = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", decay } });
            const uint32_t shaped = b.Node("Multiply (Audio)");
            const uint32_t loudness = b.Node("Gain");
            const uint32_t output = b.Node("Gain", { { "Gain", level } });
            b.Link(noteOn, 0, envelope, 0);
            b.Link(source, 0, shaped, 0);
            b.Link(envelope, 0, shaped, 1);
            b.Link(shaped, 0, loudness, 0);
            b.Link(velocity, 0, loudness, 1);
            b.Link(loudness, 0, output, 0);
            b.ToOutput(output, 0, envelope, 2);
        }

        // A stereo Reverb effect node fed by `left` / `right` (pin 0 each), its outputs to the graph's Output. Reverb pins: In Left 0,
        // In Right 1, then its parameters by name; out Out Left 0, Out Right 1.
        void ReverbToOutput(GraphBuilder& b, uint32_t left, uint32_t leftPin, uint32_t right, uint32_t rightPin, float decay, float wetDb)
        {
            const uint32_t reverb = b.Node("Reverb", { { "Decay Time", decay }, { "Room Size", 0.8f }, { "Wet", wetDb }, { "Dry", 0.0f } });
            b.Link(left, leftPin, reverb, 0);
            b.Link(right, rightPin, reverb, 1);
            b.Link(reverb, 0, b.Graph.OutputNode, 0);
            b.Link(reverb, 1, b.Graph.OutputNode, 1);
        }

        // Soft Pad: two saws 8 cents apart and a sine an octave down -> Ladder Filter whose cutoff opens with the ADSR Envelope
        // (Value -> Map Range 400 - 2600 Hz) -> the envelope -> Velocity -> level -> Chorus -> Reverb. Slow attack and release; the
        // voice ends when its reverb has died away (no On Finished).
        void SoftPad(GraphBuilder& b)
        {
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 220.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            const uint32_t noteOff = b.Parameter(kInstrumentNoteOff, true);
            const uint32_t detuned = b.Node("Multiply", { { "B", 1.0046f } }); // +8 cents
            const uint32_t octaveDown = b.Node("Multiply", { { "B", 0.5f } });
            const uint32_t saw1 = b.Node("Oscillator", { { "Waveform", int32_t(Saw) } });
            const uint32_t saw2 = b.Node("Oscillator", { { "Waveform", int32_t(Saw) } });
            const uint32_t sub = b.Node("Oscillator", { { "Waveform", int32_t(Sine) } });
            const uint32_t saws = b.Node("Add (Audio)");
            const uint32_t all = b.Node("Add (Audio)");
            const uint32_t envelope = b.Node("ADSR Envelope", { { "Attack Time", 1.2f }, { "Decay Time", 1.5f }, { "Sustain Level", 0.75f },
                                                                { "Release Time", 1.4f } });
            const uint32_t cutoff = b.Node("Map Range", { { "Out Min", 400.0f }, { "Out Max", 2600.0f } });
            const uint32_t filter = b.Node("Ladder Filter", { { "Resonance", 0.15f } });
            const uint32_t shaped = b.Node("Multiply (Audio)");
            const uint32_t loudness = b.Node("Gain");
            const uint32_t level = b.Node("Gain", { { "Gain", 0.12f } });
            const uint32_t chorus = b.Node("Chorus", { { "Mix", 0.5f } });
            b.Link(frequency, 0, detuned, 0);
            b.Link(frequency, 0, octaveDown, 0);
            b.Link(frequency, 0, saw1, 1);
            b.Link(detuned, 0, saw2, 1);
            b.Link(octaveDown, 0, sub, 1);
            b.Link(saw1, 0, saws, 0);
            b.Link(saw2, 0, saws, 1);
            b.Link(saws, 0, all, 0);
            b.Link(sub, 0, all, 1);
            b.Link(noteOn, 0, envelope, 0);
            b.Link(noteOff, 0, envelope, 1);
            b.Link(envelope, 1, cutoff, 0);
            b.Link(all, 0, filter, 0);
            b.Link(cutoff, 0, filter, 1);
            b.Link(filter, 0, shaped, 0);
            b.Link(envelope, 0, shaped, 1);
            b.Link(shaped, 0, loudness, 0);
            b.Link(velocity, 0, loudness, 1);
            b.Link(loudness, 0, level, 0);
            b.Link(level, 0, chorus, 0);
            b.Link(level, 0, chorus, 1);
            ReverbToOutput(b, chorus, 0, chorus, 1, 2.2f, -8.0f);
        }

        // Glass Bell: four sine partials at the modes of a free bar (1, 2.756, 5.404, 8.933 x the frequency; Fletcher & Rossing,
        // The Physics of Musical Instruments, 2nd ed., section 2.15), each with its own exponential AD Envelope (higher partials
        // die sooner), summed -> Velocity -> level -> Reverb. It rings on after Note Off, like a struck bar.
        void GlassBell(GraphBuilder& b)
        {
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 880.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            b.Parameter(kInstrumentNoteOff, true);
            const float ratios[4] = { 1.0f, 2.756f, 5.404f, 8.933f };
            const float amplitudes[4] = { 1.0f, 0.45f, 0.22f, 0.1f };
            const float decays[4] = { 2.4f, 1.1f, 0.55f, 0.28f };
            uint32_t sum = 0;
            for (int i = 0; i < 4; ++i)
            {
                const uint32_t partialFrequency = b.Node("Multiply", { { "B", ratios[i] } });
                const uint32_t oscillator = b.Node("Oscillator", { { "Waveform", int32_t(Sine) } });
                const uint32_t envelope = b.Node("AD Envelope", { { "Attack", 0.002f }, { "Decay", decays[i] } });
                const uint32_t shaped = b.Node("Multiply (Audio)");
                const uint32_t amplitude = b.Node("Gain", { { "Gain", amplitudes[i] } });
                b.Link(frequency, 0, partialFrequency, 0);
                b.Link(partialFrequency, 0, oscillator, 1);
                b.Link(noteOn, 0, envelope, 0);
                b.Link(oscillator, 0, shaped, 0);
                b.Link(envelope, 0, shaped, 1);
                b.Link(shaped, 0, amplitude, 0);
                if (sum == 0)
                    sum = amplitude;
                else
                {
                    const uint32_t add = b.Node("Add (Audio)");
                    b.Link(sum, 0, add, 0);
                    b.Link(amplitude, 0, add, 1);
                    sum = add;
                }
            }
            const uint32_t loudness = b.Node("Gain");
            const uint32_t level = b.Node("Gain", { { "Gain", 0.2f } });
            b.Link(sum, 0, loudness, 0);
            b.Link(velocity, 0, loudness, 1);
            b.Link(loudness, 0, level, 0);
            ReverbToOutput(b, level, 0, level, 0, 2.5f, -6.0f);
        }

        float KeyToFrequency(int32_t key) { return 440.0f * std::exp2((static_cast<float>(key) - 69.0f) / 12.0f); }

        // ---- Writing songs in code ------------------------------------------------------------------------------------------

        // Notes one after another: {key, beats}; key 0 is a rest.
        void Line(MusicTrack& track, double& at, std::initializer_list<std::pair<int32_t, double>> notes, float velocity = 0.8f, double gate = 0.92)
        {
            for (const auto& [key, beats] : notes)
            {
                if (key > 0)
                    track.Notes.push_back({ at, beats * gate, key, velocity });
                at += beats;
            }
        }

        // One bar of the common rock beat (kick 1 and 3, snare 2 and 4, closed hat on every eighth) at `bar`.
        void BasicBeat(MusicTrack& drums, double bar, bool openHatAtEnd = false)
        {
            const double at = bar * 4.0;
            for (double beat : { 0.0, 2.0 })
                drums.Notes.push_back({ at + beat, 0.25, 36, 0.95f });
            for (double beat : { 1.0, 3.0 })
                drums.Notes.push_back({ at + beat, 0.25, 38, 0.85f });
            for (int i = 0; i < 8; ++i)
            {
                const bool open = openHatAtEnd && i == 7;
                drums.Notes.push_back({ at + i * 0.5, 0.25, open ? 46 : 42, i % 2 == 0 ? 0.7f : 0.5f });
            }
        }

        MusicTrack Track(const char* name, const char* instrument, float gainDb, float pan = 0.0f, bool drums = false)
        {
            MusicTrack track;
            track.Name = name;
            track.Instrument = instrument;
            track.GainDb = gainDb;
            track.Pan = pan;
            track.Drums = drums;
            return track;
        }

        // Korobeiniki: Russian folk song (lyrics Nikolay Nekrasov, 1861), public domain. Melody as commonly sung; the bass line
        // and the drum beat are written for this test.
        MusicSong Korobeiniki()
        {
            MusicSong song;
            song.Name = "Korobeiniki";
            song.Tempo = 140.0;
            MusicTrack lead = Track("Lead", "Square Lead", -4.0f, -0.1f);
            MusicTrack bass = Track("Bass", "Triangle Bass", -3.0f);
            MusicTrack drums = Track("Drums", "Chip Drums", -6.0f, 0.0f, true);
            for (int repeat = 0; repeat < 2; ++repeat)
            {
                double at = repeat * 32.0;
                const double e = 0.5; // an eighth
                Line(lead, at, { { 76, 2 * e }, { 71, e }, { 72, e }, { 74, 2 * e }, { 72, e }, { 71, e },
                                 { 69, 2 * e }, { 69, e }, { 72, e }, { 76, 2 * e }, { 74, e }, { 72, e },
                                 { 71, 3 * e }, { 72, e }, { 74, 2 * e }, { 76, 2 * e },
                                 { 72, 2 * e }, { 69, 2 * e }, { 69, 4 * e },
                                 { 0, e }, { 74, 2 * e }, { 77, e }, { 81, 2 * e }, { 79, e }, { 77, e },
                                 { 76, 3 * e }, { 72, e }, { 76, 2 * e }, { 74, e }, { 72, e },
                                 { 71, 2 * e }, { 71, e }, { 72, e }, { 74, 2 * e }, { 76, 2 * e },
                                 { 72, 2 * e }, { 69, 2 * e }, { 69, 4 * e } });
                const int32_t roots[8] = { 40, 45, 40, 45, 38, 36, 40, 45 }; // E A E A D C E A
                for (int bar = 0; bar < 8; ++bar)
                {
                    const double barStart = repeat * 32.0 + bar * 4.0;
                    for (int i = 0; i < 8; ++i)
                        bass.Notes.push_back({ barStart + i * 0.5, 0.45, roots[bar] + (i % 2 ? 12 : 0), 0.8f });
                    BasicBeat(drums, repeat * 8 + bar, bar % 2 == 1);
                }
            }
            song.Tracks = { lead, bass, drums };
            return song;
        }

        // Ode to Joy: Ludwig van Beethoven, Symphony No. 9 (1824), public domain. Melody in C major; the bass is written for
        // this test.
        MusicSong OdeToJoy()
        {
            MusicSong song;
            song.Name = "Ode to Joy";
            song.Tempo = 112.0;
            MusicTrack flute = Track("Flute", "Flute", 0.0f);
            MusicTrack bass = Track("Bass", "Triangle Bass", -6.0f);
            double at = 0.0;
            auto phraseA = [&](bool endOnC)
            {
                Line(flute, at, { { 76, 1 }, { 76, 1 }, { 77, 1 }, { 79, 1 }, { 79, 1 }, { 77, 1 }, { 76, 1 }, { 74, 1 },
                                  { 72, 1 }, { 72, 1 }, { 74, 1 }, { 76, 1 } });
                if (endOnC)
                    Line(flute, at, { { 74, 1.5 }, { 72, 0.5 }, { 72, 2 } });
                else
                    Line(flute, at, { { 76, 1.5 }, { 74, 0.5 }, { 74, 2 } });
            };
            phraseA(false);
            phraseA(true);
            Line(flute, at, { { 74, 1 }, { 74, 1 }, { 76, 1 }, { 72, 1 }, { 74, 1 }, { 76, 0.5 }, { 77, 0.5 }, { 76, 1 }, { 72, 1 },
                              { 74, 1 }, { 76, 0.5 }, { 77, 0.5 }, { 76, 1 }, { 74, 1 }, { 72, 1 }, { 74, 1 }, { 67, 2 } });
            phraseA(true);
            const int32_t halves[16][2] = { { 48, 55 }, { 43, 50 }, { 48, 55 }, { 43, 50 }, { 48, 55 }, { 43, 50 }, { 48, 55 }, { 43, 48 },
                                            { 43, 50 }, { 48, 55 }, { 43, 50 }, { 48, 43 }, { 48, 55 }, { 43, 50 }, { 48, 55 }, { 43, 48 } };
            for (int bar = 0; bar < 16; ++bar)
                for (int h = 0; h < 2; ++h)
                    bass.Notes.push_back({ bar * 4.0 + h * 2.0, 1.9, halves[bar][h], 0.7f });
            song.Tracks = { flute, bass };
            return song;
        }

        // Nox Chip Groove: written for NoxAudio as a test (Am F C G, arpeggio, bass, lead, drums).
        MusicSong ChipGroove()
        {
            MusicSong song;
            song.Name = "Nox Chip Groove";
            song.Tempo = 128.0;
            MusicTrack lead = Track("Lead", "Square Lead", -4.0f, 0.15f);
            MusicTrack arp = Track("Arp", "Pulse 25", -11.0f, -0.3f);
            MusicTrack bass = Track("Bass", "Triangle Bass", -1.0f);
            MusicTrack drums = Track("Drums", "Chip Drums", -5.0f, 0.0f, true);
            const int32_t chords[4][3] = { { 69, 72, 76 }, { 65, 69, 72 }, { 67, 72, 76 }, { 67, 71, 74 } }; // Am F C G
            const int32_t roots[4] = { 45, 41, 48, 43 };
            const int order[8] = { 0, 1, 2, 1, 0, 1, 2, 1 };
            for (int bar = 0; bar < 16; ++bar)
            {
                const int c = bar % 4;
                for (int i = 0; i < 16; ++i)
                    arp.Notes.push_back({ bar * 4.0 + i * 0.25, 0.2, chords[c][order[i % 8]] + (i >= 8 ? 12 : 0), 0.6f });
                for (int i = 0; i < 8; ++i)
                    bass.Notes.push_back({ bar * 4.0 + i * 0.5, 0.42, roots[c] + (i % 4 == 3 ? 12 : 0), 0.85f });
                BasicBeat(drums, bar, bar % 4 == 3);
            }
            double at = 16.0; // the lead comes in on bar 5
            for (int repeat = 0; repeat < 2; ++repeat)
                Line(lead, at, { { 76, 1 }, { 74, 0.5 }, { 72, 0.5 }, { 74, 1 }, { 76, 1 },
                                 { 77, 1.5 }, { 76, 0.5 }, { 72, 2 },
                                 { 79, 1 }, { 76, 1 }, { 72, 0.5 }, { 74, 0.5 }, { 76, 1 },
                                 { 74, 3 }, { 0, 1 },
                                 { 76, 1 }, { 81, 1 }, { 79, 0.5 }, { 77, 0.5 }, { 76, 1 },
                                 { 77, 1 }, { 72, 1 }, { 77, 1 }, { 81, 1 },
                                 { 79, 1.5 }, { 77, 0.5 }, { 76, 1 }, { 74, 1 },
                                 { 71, 1 }, { 74, 1 }, { 79, 2 } },
                     0.8f, 0.9);
            lead.Notes.erase(std::remove_if(lead.Notes.begin(), lead.Notes.end(), [](const MusicNote& n) { return n.Start >= 64.0; }), lead.Notes.end());
            song.Tracks = { lead, arp, bass, drums };
            return song;
        }
        // Nox Boot: a start-up sound written for Nox (not a copy of any console's): a Dmaj9 pad swells up, a Glass Bell
        // arpeggio rises through it, and a bright bell chord lands on beat 3 while a low pad note sits under it. 60 BPM, so a beat
        // is a second.
        MusicSong NoxBoot()
        {
            MusicSong song;
            song.Name = "Nox Boot";
            song.Tempo = 60.0;
            MusicTrack pad = Track("Pad", "Soft Pad", 2.0f);
            MusicTrack shimmer = Track("Shimmer", "Glass Bell", -8.0f, 0.25f);
            MusicTrack chime = Track("Chime", "Glass Bell", -1.0f, -0.1f);
            for (int32_t key : { 38, 45, 54, 64, 69 }) // D2 A2 F#3 E4 A4
                pad.Notes.push_back({ 0.0, 5.0, key, 0.8f });
            const int32_t rising[8] = { 74, 78, 81, 85, 88, 90, 93, 97 }; // D5 F#5 A5 C#6 E6 F#6 A6 C#7
            for (int i = 0; i < 8; ++i)
                shimmer.Notes.push_back({ 1.4 + i * 0.16, 0.5, rising[i], 0.45f + 0.05f * i });
            for (int32_t key : { 74, 81, 86, 90 }) // D5 A5 D6 F#6
                chime.Notes.push_back({ 3.0, 1.0, key, 0.9f });
            pad.Notes.push_back({ 3.0, 3.0, 26, 0.9f }); // D1 under the chime
            song.Tracks = { pad, shimmer, chime };
            return song;
        }
    }

    double MusicSong::LengthBeats() const
    {
        double end = 0.0;
        for (const MusicTrack& track : Tracks)
            for (const MusicNote& note : track.Notes)
                end = std::max(end, note.Start + note.Length);
        return end;
    }

    std::string MusicKeyName(int32_t key)
    {
        static const char* const kNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        const int32_t clamped = std::clamp(key, 0, 127);
        return std::string(kNames[clamped % 12]) + std::to_string(clamped / 12 - 1);
    }

    namespace
    {
        bool ParseKey(const std::string& word, int32_t& outKey)
        {
            if (word.empty())
                return false;
            if (std::isdigit(static_cast<unsigned char>(word[0])))
            {
                size_t used = 0;
                int value = -1;
                try { value = std::stoi(word, &used); } catch (...) { return false; }
                if (used != word.size() || value < 0 || value > 127)
                    return false;
                outKey = value;
                return true;
            }
            static const int kSemitone[7] = { 9, 11, 0, 2, 4, 5, 7 }; // A B C D E F G
            const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(word[0])));
            if (letter < 'A' || letter > 'G')
                return false;
            int32_t semitone = kSemitone[letter - 'A'];
            size_t i = 1;
            for (; i < word.size() && (word[i] == '#' || word[i] == 'b'); ++i)
                semitone += word[i] == '#' ? 1 : -1;
            if (i == word.size())
                return false;
            size_t used = 0;
            int octave = 0;
            try { octave = std::stoi(word.substr(i), &used); } catch (...) { return false; }
            if (i + used != word.size())
                return false;
            const int32_t key = (octave + 1) * 12 + semitone;
            if (key < 0 || key > 127)
                return false;
            outKey = key;
            return true;
        }
    }

    bool ParseNoteClipText(const std::string& text, std::vector<MusicNote>& outNotes, std::string& outError)
    {
        outNotes.clear();
        bool ok = true;
        size_t begin = 0;
        int entry = 0;
        while (begin <= text.size() && ok)
        {
            size_t end = text.find_first_of(";\n", begin);
            if (end == std::string::npos)
                end = text.size();
            const std::string entryText = text.substr(begin, end - begin);
            std::istringstream words(entryText);
            begin = end + 1;
            std::vector<std::string> parts;
            for (std::string word; words >> word;)
                parts.push_back(word);
            if (parts.empty())
                continue;
            ++entry;
            MusicNote note;
            auto number = [](const std::string& word, double& out)
            {
                char* stop = nullptr;
                out = std::strtod(word.c_str(), &stop);
                return stop && *stop == '\0' && std::isfinite(out);
            };
            double start = 0.0, length = 0.0, velocity = 0.8;
            if (parts.size() < 3 || parts.size() > 4 || !number(parts[0], start) || !number(parts[1], length) || !ParseKey(parts[2], note.Key) ||
                (parts.size() == 4 && !number(parts[3], velocity)) || start < 0.0 || length <= 0.0 || velocity < 0.0 || velocity > 1.0)
            {
                const size_t first = entryText.find_first_not_of(" \t\r");
                const size_t last = entryText.find_last_not_of(" \t\r");
                outError = "Note " + std::to_string(entry) + " (\"" + entryText.substr(first, last - first + 1) + "\"): write it as <start beat> <length in beats> <key> [velocity 0..1], e.g. 0 1 C4 0.8";
                ok = false;
                break;
            }
            note.Start = start;
            note.Length = length;
            note.Velocity = static_cast<float>(velocity);
            outNotes.push_back(note);
        }
        std::stable_sort(outNotes.begin(), outNotes.end(), [](const MusicNote& a, const MusicNote& b) { return a.Start < b.Start; });
        return ok;
    }

    std::string NoteClipText(const std::vector<MusicNote>& notes)
    {
        std::string text;
        char buffer[64];
        for (const MusicNote& note : notes)
        {
            std::snprintf(buffer, sizeof(buffer), "%s%g %g %s %g", text.empty() ? "" : "; ", note.Start, note.Length, MusicKeyName(note.Key).c_str(),
                          static_cast<double>(note.Velocity));
            text += buffer;
        }
        return text;
    }

    double NoteClipLoopBeats(const std::vector<MusicNote>& notes)
    {
        double end = 0.0;
        for (const MusicNote& note : notes)
            end = std::max(end, note.Start + note.Length);
        return std::max(4.0, std::ceil(end / 4.0 - 1e-9) * 4.0);
    }

    std::vector<std::string> BuiltInInstrumentNames()
    {
        std::vector<std::string> names = { "Flute", "Square Lead", "Pulse 25", "Triangle Bass", "Soft Pad", "Glass Bell", "Chip Kick", "Chip Snare", "Chip Hat", "Chip Open Hat",
                 "Chip Tom", "Chip Cymbal" };
        // (an Instrument node saves its choice as an index: new instruments go at the end)
        for (const VoiceInstrument& instrument : VoiceInstruments())
            names.push_back(instrument.Name);
        names.insert(names.end(), NaturalInstrumentNames().begin(), NaturalInstrumentNames().end());
        return names;
    }

    bool IsDrumKit(const std::string& instrument) { return instrument == "Studio Kit" || instrument == "Electronic Kit" || instrument == "Hand Drums" || instrument == "Hand Percussion"; }

    bool MakeBuiltInInstrument(const std::string& name, NodeGraph& outGraph)
    {
        if (MakeNaturalInstrument(name, outGraph))
            return true;
        GraphBuilder b;
        if (name == "Flute")
        {
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 440.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            const uint32_t noteOff = b.Parameter(kInstrumentNoteOff, true);
            const uint32_t flute = b.Node("Flute");
            b.Link(frequency, 0, flute, 0);
            b.Link(noteOn, 0, flute, 1);
            b.Link(noteOff, 0, flute, 2);
            b.Link(velocity, 0, flute, 3);
            b.ToOutput(flute, 0);
        }
        else if (name == "Square Lead")
            ChipSynth(b, Square, 0.5f, 0.22f, 0.004f, 0.12f, 0.6f, 0.06f);
        else if (name == "Pulse 25")
            ChipSynth(b, Square, 0.25f, 0.18f, 0.002f, 0.08f, 0.4f, 0.05f);
        else if (name == "Triangle Bass")
            ChipSynth(b, Triangle, 0.5f, 0.45f, 0.003f, 0.05f, 0.9f, 0.04f);
        else if (name == "Soft Pad")
            SoftPad(b);
        else if (name == "Glass Bell")
            GlassBell(b);
        else if (name == "Chip Kick" || name == "Chip Tom")
        {
            // A sine (kick) or triangle (tom) whose pitch falls fast: an AD Envelope's Value mapped to the frequency.
            const bool kick = name == "Chip Kick";
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 110.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            b.Parameter(kInstrumentNoteOff, true);
            const uint32_t sweep = b.Node("AD Envelope", { { "Attack", 0.0005f }, { "Decay", kick ? 0.06f : 0.12f } });
            const uint32_t oscillator = b.Node("Oscillator", { { "Waveform", kick ? int32_t(Sine) : int32_t(Triangle) } });
            b.Link(noteOn, 0, sweep, 0);
            if (kick)
            {
                // 170 Hz falling to 45 Hz
                const uint32_t pitch = b.Node("Map Range", { { "Out Min", 45.0f }, { "Out Max", 170.0f } });
                b.Link(sweep, 1, pitch, 0);
                b.Link(pitch, 0, oscillator, 1);
            }
            else
            {
                // tom: the note's frequency, starting 1.5x higher
                const uint32_t ratio = b.Node("Map Range", { { "Out Min", 1.0f }, { "Out Max", 1.5f } });
                const uint32_t multiply = b.Node("Multiply");
                b.Link(sweep, 1, ratio, 0);
                b.Link(frequency, 0, multiply, 0);
                b.Link(ratio, 0, multiply, 1);
                b.Link(multiply, 0, oscillator, 1);
            }
            ChipDrum(b, oscillator, noteOn, velocity, kick ? 0.32f : 0.28f, kick ? 0.95f : 0.6f);
        }
        else if (name == "Chip Snare")
        {
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            b.Parameter(kInstrumentFrequency, false, 180.0f);
            b.Parameter(kInstrumentNoteOff, true);
            const uint32_t noise = b.Node("Noise");
            const uint32_t highPass = b.Node("One-Pole High Pass", { { "Frequency", 900.0f } });
            const uint32_t tone = b.Node("Oscillator", { { "Waveform", int32_t(Triangle) }, { "Frequency", 185.0f } });
            const uint32_t toneEnvelope = b.Node("AD Envelope", { { "Attack", 0.001f }, { "Decay", 0.07f } });
            const uint32_t toneShaped = b.Node("Multiply (Audio)");
            const uint32_t mix = b.Node("Add (Audio)");
            b.Link(noise, 0, highPass, 0);
            b.Link(noteOn, 0, toneEnvelope, 0);
            b.Link(tone, 0, toneShaped, 0);
            b.Link(toneEnvelope, 0, toneShaped, 1);
            b.Link(highPass, 0, mix, 0);
            b.Link(toneShaped, 0, mix, 1);
            ChipDrum(b, mix, noteOn, velocity, 0.17f, 0.42f);
        }
        else if (name == "Chip Hat" || name == "Chip Open Hat" || name == "Chip Cymbal")
        {
            const float decay = name == "Chip Hat" ? 0.045f : name == "Chip Open Hat" ? 0.28f : 0.9f;
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            b.Parameter(kInstrumentFrequency, false, 8000.0f);
            b.Parameter(kInstrumentNoteOff, true);
            const uint32_t noise = b.Node("Noise");
            const uint32_t highPass = b.Node("One-Pole High Pass", { { "Frequency", name == "Chip Cymbal" ? 4500.0f : 7000.0f } });
            b.Link(noise, 0, highPass, 0);
            ChipDrum(b, highPass, noteOn, velocity, decay, name == "Chip Cymbal" ? 0.22f : 0.3f);
        }
        else
        {
            const std::vector<VoiceInstrument>& instruments = VoiceInstruments();
            const auto found = std::find_if(instruments.begin(), instruments.end(), [&](const VoiceInstrument& instrument) { return instrument.Name == name; });
            if (found == instruments.end())
                return false;
            // The voice node with the four instrument parameters on its first four pins.
            const uint32_t frequency = b.Parameter(kInstrumentFrequency, false, 440.0f);
            const uint32_t velocity = b.Parameter(kInstrumentVelocity, false, 0.8f);
            const uint32_t noteOn = b.Parameter(kInstrumentNoteOn, true);
            const uint32_t noteOff = b.Parameter(kInstrumentNoteOff, true);
            const uint32_t voice = b.Node(found->Node);
            for (const auto& [property, value] : found->Properties)
                b.Graph.Nodes.back().Properties[property] = value;
            b.Link(frequency, 0, voice, 0);
            b.Link(noteOn, 0, voice, 1);
            b.Link(noteOff, 0, voice, 2);
            b.Link(velocity, 0, voice, 3);
            b.Link(voice, 0, b.Graph.OutputNode, 0);
            b.Link(voice, 1, b.Graph.OutputNode, 1);
            b.Link(voice, 2, b.Graph.OutputNode, 2);
        }
        outGraph = std::move(b.Graph);
        return true;
    }

    std::string ChipDrumForKey(int32_t key)
    {
        switch (key)
        {
        case 35: case 36: return "Chip Kick";
        case 37: case 38: case 39: case 40: return "Chip Snare";
        case 42: case 44: return "Chip Hat";
        case 46: return "Chip Open Hat";
        case 41: case 43: case 45: case 47: case 48: case 50: return "Chip Tom";
        case 49: case 51: case 52: case 53: case 55: case 57: case 59: return "Chip Cymbal";
        default: return {};
        }
    }

    namespace
    {
        struct PreparedMod
        {
            const MusicModulator* Mod = nullptr;
            std::vector<double> Onsets;
            uint32_t Seed = 0;
        };

        std::vector<double> CollectNoteOnsets(const MusicTrack& track)
        {
            std::vector<double> onsets;
            onsets.reserve(track.Notes.size());
            for (const MusicNote& note : track.Notes)
                onsets.push_back(note.Start);
            std::sort(onsets.begin(), onsets.end());
            return onsets;
        }

        std::vector<double> CollectSidechainOnsets(const MusicSong& song, const std::string& sidechainTrack)
        {
            if (sidechainTrack.empty())
                return {};
            for (const MusicTrack& other : song.Tracks)
                if (other.Name == sidechainTrack && other.Heard())
                    return CollectNoteOnsets(other);
            return {};
        }

        float PhaseFromOnsets(double beat, const std::vector<double>& onsets, double rateBeats, double loopBeats)
        {
            if (!onsets.empty())
            {
                const auto it = std::upper_bound(onsets.begin(), onsets.end(), beat);
                double elapsed = 0.0;
                if (it != onsets.begin())
                    elapsed = beat - *std::prev(it);
                else if (loopBeats > 0.0)
                    elapsed = beat - (onsets.back() - loopBeats);
                else
                    return 1.0f;
                return static_cast<float>(std::clamp(elapsed / rateBeats, 0.0, 1.0));
            }
            const double cycle = beat / rateBeats;
            return static_cast<float>(cycle - std::floor(cycle));
        }

        float HashBipolar(uint64_t step, uint32_t seed)
        {
            uint64_t x = (step + 1ull) * 0x9E3779B97F4A7C15ull ^ (static_cast<uint64_t>(seed) * 0xBF58476D1CE4E5B9ull);
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            x = x ^ (x >> 31);
            return static_cast<float>(x >> 40) / 8388608.0f - 1.0f;
        }

        // Evaluates a modulator at `beat`.
        // LFO & Random return bipolar [-1, +1]; Heart & Envelope return unipolar [0, 1] (peak at onset, decaying to 0).
        float EvaluateModSource(const PreparedMod& pm, double beat, double loopBeats)
        {
            const MusicModulator& mod = *pm.Mod;
            const double rate = std::max(static_cast<double>(mod.RateBeats), 0.03125);
            switch (mod.Source)
            {
            case ModSourceType::LFO:
            {
                const double cycle = beat / rate;
                const double p = cycle - std::floor(cycle);
                switch (mod.Shape)
                {
                case 1: // Triangle (starts at 0)
                {
                    const double q = p + 0.25 - std::floor(p + 0.25);
                    return static_cast<float>(1.0 - 4.0 * std::fabs(q - 0.5));
                }
                case 2: // Saw
                    return static_cast<float>(2.0 * p - 1.0);
                case 3: // Square
                    return p < 0.5 ? 1.0f : -1.0f;
                default: // Sine
                    return static_cast<float>(std::sin(2.0 * kPi * p));
                }
            }
            case ModSourceType::Heart:
            {
                const float u = PhaseFromOnsets(beat, pm.Onsets, rate, loopBeats);
                if (mod.Shape == 1) // Pulse (heartbeat double-pulse)
                {
                    const float p1 = std::exp(-8.0f * u);
                    const float p2 = u > 0.22f ? 0.6f * std::exp(-10.0f * (u - 0.22f)) : 0.0f;
                    return std::clamp(p1 + p2, 0.0f, 1.0f);
                }
                // Pump (sidechain ducking envelope: 1.0 right at kick/beat, smooth recovery to 0.0)
                if (u < 0.03f)
                    return u / 0.03f;
                return std::pow(1.0f - (u - 0.03f) / 0.97f, 1.8f);
            }
            case ModSourceType::Envelope:
            {
                const float u = PhaseFromOnsets(beat, pm.Onsets, rate, loopBeats);
                if (u < 0.02f)
                    return u / 0.02f;
                return std::pow(1.0f - (u - 0.02f) / 0.98f, 1.6f);
            }
            case ModSourceType::Random:
            {
                const double cycle = std::max(0.0, beat / rate);
                const uint64_t step = static_cast<uint64_t>(std::floor(cycle));
                const float a = HashBipolar(step, pm.Seed);
                if (mod.Shape == 1)
                {
                    const float b = HashBipolar(step + 1, pm.Seed);
                    const float t = static_cast<float>(cycle - std::floor(cycle));
                    const float s = t * t * (3.0f - 2.0f * t);
                    return a + (b - a) * s;
                }
                return a;
            }
            }
            return 0.0f;
        }

        float ModToParamDelta(const PreparedMod& pm, double beat, double loopBeats)
        {
            const MusicModulator& mod = *pm.Mod;
            const float val = EvaluateModSource(pm, beat, loopBeats);
            if (mod.Source == ModSourceType::Heart)
                return mod.Shape == 0 ? -mod.Depth * val : mod.Depth * val;
            if (mod.Source == ModSourceType::Envelope)
                return mod.Depth * val;
            return 0.5f * mod.Depth * val; // LFO / Random bipolar
        }

        bool RunEffectModulated(std::vector<float>& audio, AudioEffectType type, const std::vector<std::pair<std::string, float>>& parameters, double beatSeconds,
                                float rate, bool loop, bool send, const std::vector<PreparedMod>& effectMods, double loopBeats, std::string& outError)
        {
            const std::unique_ptr<AudioEffect> effect = CreateAudioEffect(type, rate);
            if (!effect)
            {
                outError = "The effect " + std::string(AudioEffectTypeToString(type)) + " cannot be made.";
                return false;
            }
            const size_t frames = audio.size() / 2;
            const double seconds = static_cast<double>(frames) / rate;
            auto set = [&](const char* name, float value)
            {
                if (const int32_t index = FindAudioEffectParameter(type, name); index >= 0)
                    effect->SetParameter(static_cast<uint32_t>(index), value);
            };
            bool hasBpmOverride = false;
            for (const auto& [name, value] : parameters)
            {
                if (type == AudioEffectType::Delay && name == "Beats")
                {
                    set("Time Left", static_cast<float>(value * beatSeconds * 1000.0));
                    set("Time Right", static_cast<float>(value * beatSeconds * 1000.0));
                    continue;
                }
                if ((type == AudioEffectType::Tremolo || type == AudioEffectType::TapeStop) && name == "Beats" && beatSeconds > 0.0 && value > 0.0f)
                {
                    const int32_t rateIdx = FindAudioEffectParameter(type, "Rate");
                    if (rateIdx >= 0)
                    {
                        const AudioEffectParameterInfo& info = GetAudioEffectInfo(type).Parameters[static_cast<size_t>(rateIdx)];
                        effect->SetParameter(static_cast<uint32_t>(rateIdx), std::clamp(static_cast<float>(1.0 / (value * beatSeconds)), info.Min, info.Max));
                    }
                    continue;
                }
                if (type == AudioEffectType::Stutter && name == "BPM")
                    hasBpmOverride = true;
                const int32_t index = FindAudioEffectParameter(type, name);
                if (index < 0)
                {
                    outError = "The " + std::string(AudioEffectTypeToString(type)) + " effect has no parameter \"" + name + "\".";
                    return false;
                }
                const AudioEffectParameterInfo& info = GetAudioEffectInfo(type).Parameters[static_cast<size_t>(index)];
                effect->SetParameter(static_cast<uint32_t>(index), std::clamp(value, info.Min, info.Max));
            }
            if (type == AudioEffectType::Stutter && !hasBpmOverride && beatSeconds > 0.0)
                set("BPM", std::clamp(static_cast<float>(60.0 / beatSeconds), 40.0f, 240.0f));
            if (send)
            {
                set("Wet", 0.0f);
                set("Dry", AudioDSP::kSilenceDb);
            }
            const int32_t lfo = FindAudioEffectParameter(type, "Rate");
            if (loop && lfo >= 0 && seconds > 0.0)
                effect->SetParameter(static_cast<uint32_t>(lfo), static_cast<float>(std::max(1.0, std::round(effect->GetParameter(static_cast<uint32_t>(lfo)) * seconds)) / seconds));

            struct ParamTarget
            {
                uint32_t Index = 0;
                float BaseNorm = 0.0f;
                const AudioEffectParameterInfo* Info = nullptr;
                std::vector<const PreparedMod*> Mods;
            };
            std::vector<ParamTarget> paramTargets;
            if (!effectMods.empty())
            {
                const AudioEffectInfo& info = GetAudioEffectInfo(type);
                for (const PreparedMod& pm : effectMods)
                {
                    const int32_t idx = FindAudioEffectParameter(type, pm.Mod->Parameter);
                    if (idx < 0)
                        continue;
                    auto it = std::find_if(paramTargets.begin(), paramTargets.end(), [&](const ParamTarget& pt) { return pt.Index == static_cast<uint32_t>(idx); });
                    if (it == paramTargets.end())
                    {
                        const AudioEffectParameterInfo& pInfo = info.Parameters[static_cast<size_t>(idx)];
                        const float baseVal = effect->GetParameter(static_cast<uint32_t>(idx));
                        float baseNorm = 0.0f;
                        if (pInfo.Logarithmic && pInfo.Min > 0.0f && pInfo.Max > pInfo.Min)
                            baseNorm = std::log(std::clamp(baseVal, pInfo.Min, pInfo.Max) / pInfo.Min) / std::log(pInfo.Max / pInfo.Min);
                        else
                            baseNorm = (baseVal - pInfo.Min) / std::max(pInfo.Max - pInfo.Min, 1e-9f);
                        paramTargets.push_back({ static_cast<uint32_t>(idx), std::clamp(baseNorm, 0.0f, 1.0f), &pInfo, { &pm } });
                    }
                    else
                    {
                        it->Mods.push_back(&pm);
                    }
                }
            }

            auto applyModsAt = [&](size_t frameAt)
            {
                if (paramTargets.empty() || beatSeconds <= 0.0)
                    return;
                const double beat = (static_cast<double>(frameAt) / static_cast<double>(rate)) / beatSeconds;
                for (const ParamTarget& pt : paramTargets)
                {
                    float delta = 0.0f;
                    for (const PreparedMod* pm : pt.Mods)
                        delta += ModToParamDelta(*pm, beat, loopBeats);
                    const float norm = std::clamp(pt.BaseNorm + delta, 0.0f, 1.0f);
                    const AudioEffectParameterInfo& pInfo = *pt.Info;
                    float val = 0.0f;
                    if (pInfo.Logarithmic && pInfo.Min > 0.0f && pInfo.Max > pInfo.Min)
                        val = pInfo.Min * std::pow(pInfo.Max / pInfo.Min, norm);
                    else
                        val = pInfo.Min + norm * (pInfo.Max - pInfo.Min);
                    effect->SetParameter(pt.Index, std::clamp(val, pInfo.Min, pInfo.Max));
                }
            };

            const size_t blend = loop ? std::min<size_t>(static_cast<size_t>(rate * 0.1f), frames / 4) : 0;
            const std::vector<float> dry(audio.begin(), audio.begin() + static_cast<ptrdiff_t>(blend * 2));
            std::vector<float> left(AudioEffect::MaxFrames), right(AudioEffect::MaxFrames);
            const int warmUps = loop && seconds > 0.0 ? static_cast<int>(std::ceil(20.0 / seconds)) : 0;
            for (int pass = 0; pass <= warmUps; ++pass)
                for (size_t at = 0; at < frames; at += AudioEffect::MaxFrames)
                {
                    applyModsAt(at);
                    const uint32_t count = static_cast<uint32_t>(std::min<size_t>(AudioEffect::MaxFrames, frames - at));
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        left[i] = audio[(at + i) * 2];
                        right[i] = audio[(at + i) * 2 + 1];
                    }
                    effect->Process(left.data(), right.data(), count);
                    if (pass == warmUps)
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            audio[(at + i) * 2] = left[i];
                            audio[(at + i) * 2 + 1] = right[i];
                        }
                }
            // What the effect moves inside (a reverb's modulated lines) is not back where it was after one round: the sound that would
            // follow the end goes over into the start, so there is no step between them.
            for (size_t at = 0; at < blend; at += AudioEffect::MaxFrames)
            {
                applyModsAt(at);
                const uint32_t count = static_cast<uint32_t>(std::min<size_t>(AudioEffect::MaxFrames, blend - at));
                for (uint32_t i = 0; i < count; ++i)
                {
                    left[i] = dry[(at + i) * 2];
                    right[i] = dry[(at + i) * 2 + 1];
                }
                effect->Process(left.data(), right.data(), count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    const float x = static_cast<float>(at + i) / static_cast<float>(blend);
                    const float in = x * x * (3.0f - 2.0f * x);
                    audio[(at + i) * 2] = left[i] + (audio[(at + i) * 2] - left[i]) * in;
                    audio[(at + i) * 2 + 1] = right[i] + (audio[(at + i) * 2 + 1] - right[i]) * in;
                }
            }
            return true;
        }
    }

    bool RunEffect(std::vector<float>& audio, AudioEffectType type, const std::vector<std::pair<std::string, float>>& parameters, double beatSeconds,
                   float rate, bool loop, bool send, std::string& outError)
    {
        return RunEffectModulated(audio, type, parameters, beatSeconds, rate, loop, send, {}, 0.0, outError);
    }

    namespace
    {
        // ---- The mix of a song ------------------------------------------------------------------------------------------------

        bool HasMix(const MusicSong& song)
        {
            return song.Loop || !song.Master.empty() || song.LoudnessLufs < 0.0f || song.VolumeDb != 0.0f || song.SoftLimit ||
                   std::any_of(song.Tracks.begin(), song.Tracks.end(), [](const MusicTrack& track)
                   {
                       return !track.Effects.empty() || !track.Modulations.empty() || track.ReverbSendDb > AudioDSP::kSilenceDb || track.DelaySendDb > AudioDSP::kSilenceDb ||
                              !track.DuckBy.empty() || !track.Fade.empty() || !track.Layer.empty();
                   });
        }

        double SongEndBeats(const MusicSong& song)
        {
            if (song.LoopBeats > 0.0)
                return song.LoopBeats;
            return std::max(std::ceil(song.LengthBeats() / song.BeatsPerBar - 1e-6), 1.0) * song.BeatsPerBar;
        }

        // Swing and humanise: where a player would really have put the notes.
        void Perform(MusicSong& song)
        {
            const double grid = song.SwingGrid;
            const double late = 1.0 + std::clamp(song.Swing, 0.0f, 1.0f) / 3.0; // the first of each pair takes this much of a grid step
            auto swung = [&](double beat)
            {
                const double pair = std::floor(beat / (2.0 * grid)) * 2.0 * grid;
                const double in = (beat - pair) / grid;
                return pair + grid * (in < 1.0 ? in * late : late + (in - 1.0) * (2.0 - late));
            };
            uint32_t random = song.HumanizeSeed * 2654435761u + 77u;
            auto bipolar = [&]() // xorshift32; two of them: small offsets are likelier than large ones
            {
                float sum = 0.0f;
                for (int i = 0; i < 2; ++i)
                {
                    random = random ? random : 1u;
                    random ^= random << 13;
                    random ^= random >> 17;
                    random ^= random << 5;
                    sum += static_cast<float>(random >> 8) / 16777216.0f - 0.5f;
                }
                return sum;
            };
            const double beatsPerMs = song.Tempo / 60000.0;
            for (MusicTrack& track : song.Tracks)
                for (MusicNote& note : track.Notes)
                {
                    if (song.Swing > 0.0f)
                    {
                        const double end = swung(note.Start + note.Length);
                        note.Start = swung(note.Start);
                        note.Length = std::max(end - note.Start, 0.01);
                    }
                    if (song.HumanizeMs > 0.0f)
                        note.Start = std::max(note.Start + bipolar() * song.HumanizeMs * beatsPerMs, 0.0);
                    if (song.HumanizeVelocity > 0.0f)
                        note.Velocity = std::clamp(note.Velocity * (1.0f + bipolar() * song.HumanizeVelocity), 0.01f, 1.0f);
                }
        }

        // The track's gain over the song in frames: its fader, its Fade, its ducking.
        std::vector<float> TrackGain(const MusicSong& song, const MusicTrack& track, size_t frames, float rate, bool loop)
        {
            std::vector<float> gain(frames, AudioDSP::DbToGain(track.GainDb));
            const double framesPerBeat = song.BeatsToSeconds(1.0) * rate;
            if (!track.Fade.empty())
                for (size_t i = 0; i < frames; ++i)
                {
                    const double beat = static_cast<double>(i) / framesPerBeat;
                    const auto after = std::upper_bound(track.Fade.begin(), track.Fade.end(), beat, [](double b, const MusicFadePoint& p) { return b < p.Beat; });
                    float db;
                    if (after == track.Fade.begin())
                        db = after->Db;
                    else if (after == track.Fade.end())
                        db = track.Fade.back().Db;
                    else
                    {
                        const MusicFadePoint& before = *(after - 1);
                        db = before.Db + (after->Db - before.Db) * static_cast<float>((beat - before.Beat) / (after->Beat - before.Beat));
                    }
                    gain[i] *= AudioDSP::DbToGain(db);
                }
            if (!track.DuckBy.empty() && track.DuckDb > 0.0f)
            {
                std::vector<float> down(frames, 0.0f); // dB
                const ptrdiff_t dip = static_cast<ptrdiff_t>(0.006f * rate); // (down just ahead of the note, so its attack is clear)
                const ptrdiff_t back = std::max<ptrdiff_t>(static_cast<ptrdiff_t>(track.DuckBeats * framesPerBeat), 1);
                for (const MusicTrack& other : song.Tracks)
                    if (other.Name == track.DuckBy && other.Heard())
                        for (const MusicNote& note : other.Notes)
                        {
                            if (track.DuckKey >= 0 && note.Key != track.DuckKey)
                                continue;
                            const ptrdiff_t start = static_cast<ptrdiff_t>(std::llround(note.Start * framesPerBeat));
                            for (ptrdiff_t i = -dip; i < back; ++i)
                            {
                                ptrdiff_t at = start + i;
                                if (loop)
                                    at = ((at % static_cast<ptrdiff_t>(frames)) + static_cast<ptrdiff_t>(frames)) % static_cast<ptrdiff_t>(frames);
                                if (at < 0 || at >= static_cast<ptrdiff_t>(frames))
                                    continue;
                                const float x = i < 0 ? 1.0f + static_cast<float>(i) / static_cast<float>(dip) : 1.0f - static_cast<float>(i) / static_cast<float>(back);
                                down[static_cast<size_t>(at)] = std::max(down[static_cast<size_t>(at)], track.DuckDb * x * x * (3.0f - 2.0f * x));
                            }
                        }
                for (size_t i = 0; i < frames; ++i)
                    gain[i] *= AudioDSP::DbToLinear(-down[i]);
            }
            return gain;
        }
    }

    MusicSong PerformSong(const MusicSong& song)
    {
        MusicSong performed = song;
        if (song.Swing > 0.0f || song.HumanizeMs > 0.0f || song.HumanizeVelocity > 0.0f)
            Perform(performed);
        performed.Swing = performed.HumanizeMs = performed.HumanizeVelocity = 0.0f; // (done: not a second time)
        return performed;
    }

    size_t SongFrames(const MusicSong& song, float sampleRate, size_t longest)
    {
        const size_t frames = static_cast<size_t>(std::llround(SongEndBeats(song) * song.BeatsToSeconds(1.0) * sampleRate));
        // room for the longest reverb and echo to die away (the silent end is trimmed)
        return song.Loop ? frames : std::max(frames, longest) + static_cast<size_t>(sampleRate * 12.0f);
    }

    std::vector<float> TrackEnvelope(const MusicSong& song, const MusicTrack& track, size_t frames, float sampleRate)
    {
        if (track.Fade.empty() && (track.DuckBy.empty() || track.DuckDb <= 0.0f))
            return {};
        MusicTrack unity = track;
        unity.GainDb = 0.0f;
        return TrackGain(song, unity, frames, sampleRate, song.Loop);
    }

    float SoftLimitSample(float sample)
    {
        const float a = std::fabs(sample);
        if (a <= 0.85f)
            return sample;
        const float limited = 0.85f + 0.135f * std::tanh((a - 0.85f) / 0.135f);
        return sample < 0.0f ? -limited : limited;
    }

    bool RenderTrackEffects(const MusicSong& song, size_t index, float rate, size_t frames, std::vector<float>& audio, std::vector<std::string>& outWarnings,
                            std::string& outError)
    {
        if (audio.empty() || frames == 0)
            return true;
        const MusicTrack& track = song.Tracks[index];
        if (song.Loop)
            for (size_t i = frames * 2; i < audio.size(); ++i) // what rings on past the end is heard over the start
                audio[i % (frames * 2)] += audio[i];
        audio.resize(frames * 2, 0.0f);
        const double beatSeconds = song.BeatsToSeconds(1.0);
        const double loopBeats = song.Loop ? SongEndBeats(song) : 0.0;
        const std::vector<double> trackOnsets = track.Modulations.empty() ? std::vector<double>{} : CollectNoteOnsets(track);
        auto makePrepared = [&](const MusicModulator& mod, size_t mIdx) -> PreparedMod
        {
            PreparedMod pm;
            pm.Mod = &mod;
            pm.Seed = static_cast<uint32_t>(index * 1000003u + mIdx * 7919u + 31u);
            if (mod.Source == ModSourceType::Heart && !mod.SidechainTrack.empty())
                pm.Onsets = CollectSidechainOnsets(song, mod.SidechainTrack);
            else if (mod.Source == ModSourceType::Envelope)
                pm.Onsets = trackOnsets;
            return pm;
        };

        for (size_t eIdx = 0; eIdx < track.Effects.size(); ++eIdx)
        {
            const MusicEffect& effect = track.Effects[eIdx];
            if (effect.Bypass)
                continue;
            if (effect.Type == AudioEffectType::Count)
            {
                outWarnings.push_back(track.Name + ": an effect this version does not know is left out (it stays in the song).");
                continue;
            }
            std::vector<PreparedMod> effectMods;
            for (size_t mIdx = 0; mIdx < track.Modulations.size(); ++mIdx)
            {
                const MusicModulator& mod = track.Modulations[mIdx];
                if (!mod.Bypass && mod.Target == ModTargetType::EffectParam && mod.EffectIndex == static_cast<int>(eIdx))
                    effectMods.push_back(makePrepared(mod, mIdx));
            }
            if (!RunEffectModulated(audio, effect.Type, effect.Parameters, beatSeconds, rate, song.Loop, false, effectMods, loopBeats, outError))
                return false;
        }

        // Track-level Volume (tremolo / Heart BPM & sidechain pump) and Pan (auto-pan / random pan) modulations.
        std::vector<PreparedMod> volPanMods;
        for (size_t mIdx = 0; mIdx < track.Modulations.size(); ++mIdx)
        {
            const MusicModulator& mod = track.Modulations[mIdx];
            if (!mod.Bypass && (mod.Target == ModTargetType::Volume || mod.Target == ModTargetType::Pan))
                volPanMods.push_back(makePrepared(mod, mIdx));
        }
        if (!volPanMods.empty() && beatSeconds > 0.0)
        {
            auto evalGains = [&](size_t frameAt, float& outL, float& outR)
            {
                const double beat = (static_cast<double>(frameAt) / static_cast<double>(rate)) / beatSeconds;
                float vol = 1.0f;
                float pan = 0.0f;
                for (const PreparedMod& pm : volPanMods)
                {
                    const MusicModulator& mod = *pm.Mod;
                    const float val = EvaluateModSource(pm, beat, loopBeats);
                    if (mod.Target == ModTargetType::Volume)
                    {
                        if (mod.Source == ModSourceType::Heart)
                        {
                            if (mod.Shape == 0) // Pump: duck on beat/kick
                                vol *= std::clamp(1.0f - mod.Depth * val, 0.0f, 2.0f);
                            else // Pulse: rhythmic accent gate
                                vol *= std::clamp((1.0f - mod.Depth) + mod.Depth * val, 0.0f, 2.0f);
                        }
                        else if (mod.Source == ModSourceType::Envelope)
                        {
                            vol *= mod.Depth >= 0.0f ? std::clamp(1.0f + mod.Depth * (val - 1.0f), 0.0f, 2.0f)
                                                     : std::clamp(1.0f + mod.Depth * val, 0.0f, 2.0f);
                        }
                        else // LFO / Random tremolo (stays <= 1.0 when Depth > 0)
                        {
                            vol *= std::clamp(1.0f + 0.5f * mod.Depth * (val - 1.0f), 0.0f, 2.0f);
                        }
                    }
                    else if (mod.Target == ModTargetType::Pan)
                    {
                        if (mod.Source == ModSourceType::Heart || mod.Source == ModSourceType::Envelope)
                            pan += mod.Depth * (val * 2.0f - 1.0f);
                        else
                            pan += mod.Depth * val;
                    }
                }
                pan = std::clamp(pan, -1.0f, 1.0f);
                const float angle = (pan + 1.0f) * 0.25f * static_cast<float>(kPi);
                outL = vol * std::cos(angle) * 1.41421356f;
                outR = vol * std::sin(angle) * 1.41421356f;
            };

            constexpr size_t kSubBlock = 64;
            float curL = 1.0f, curR = 1.0f;
            evalGains(0, curL, curR);
            for (size_t at = 0; at < frames; at += kSubBlock)
            {
                const size_t count = std::min(kSubBlock, frames - at);
                float nextL = curL, nextR = curR;
                evalGains(at + count, nextL, nextR);
                const float stepL = (nextL - curL) / static_cast<float>(count);
                const float stepR = (nextR - curR) / static_cast<float>(count);
                for (size_t i = 0; i < count; ++i)
                {
                    curL += stepL;
                    curR += stepR;
                    audio[(at + i) * 2] *= curL;
                    audio[(at + i) * 2 + 1] *= curR;
                }
            }
        }
        return true;
    }

    // The tracks' dry sound (unity gain, centre) -> the finished song and its stems.
    bool MixTracks(const MusicSong& song, const MusicTrackSource& trackAudio, const MusicMixSettings& settings, MusicRenderResult& out, std::string& outError)
    {
        const float rate = settings.SampleRate;
        const size_t frames = settings.Frames;
        const bool finish = settings.Finish;
        const double beatSeconds = song.BeatsToSeconds(1.0);
        if (frames == 0)
            return true;

        struct Layer
        {
            std::string Name;
            std::vector<float> Mix, Reverb, Delay;
        };
        std::vector<Layer> layers = { { "", std::vector<float>(frames * 2), {}, {} } }; // the base first
        for (size_t t = 0; t < song.Tracks.size(); ++t)
        {
            const MusicTrack& track = song.Tracks[t];
            const std::vector<float>* source = trackAudio(t);
            if (!source || source->empty())
                continue;
            const std::vector<float>& audio = *source;

            auto layer = std::find_if(layers.begin(), layers.end(), [&](const Layer& l) { return l.Name == track.Layer; });
            if (layer == layers.end())
                layer = layers.insert(layers.end(), { track.Layer, std::vector<float>(frames * 2), {}, {} });
            const std::vector<float> gain = TrackGain(song, track, frames, rate, song.Loop);
            const double angle = (std::clamp(track.Pan, -1.0f, 1.0f) + 1.0) * kPi / 4.0;
            const float left = static_cast<float>(std::cos(angle) * std::sqrt(2.0)), right = static_cast<float>(std::sin(angle) * std::sqrt(2.0));
            const float toReverb = AudioDSP::DbToGain(track.ReverbSendDb), toDelay = AudioDSP::DbToGain(track.DelaySendDb);
            if (toReverb > 0.0f)
                layer->Reverb.resize(frames * 2, 0.0f);
            if (toDelay > 0.0f)
                layer->Delay.resize(frames * 2, 0.0f);
            const size_t heard = std::min(frames, audio.size() / 2);
            for (size_t i = 0; i < heard; ++i)
            {
                const float l = audio[i * 2] * gain[i] * left, r = audio[i * 2 + 1] * gain[i] * right;
                layer->Mix[i * 2] += l;
                layer->Mix[i * 2 + 1] += r;
                if (toReverb > 0.0f)
                {
                    layer->Reverb[i * 2] += l * toReverb;
                    layer->Reverb[i * 2 + 1] += r * toReverb;
                }
                if (toDelay > 0.0f)
                {
                    layer->Delay[i * 2] += l * toDelay;
                    layer->Delay[i * 2 + 1] += r * toDelay;
                }
            }
        }

        // Each layer through its own reverb, delay and master effects: what a layer brings, and nothing else, is in its stem.
        std::vector<float> mix(frames * 2, 0.0f);
        for (Layer& layer : layers)
        {
            for (auto [buffer, type, parameters] : { std::make_tuple(&layer.Reverb, AudioEffectType::Reverb, &song.Reverb),
                                                     std::make_tuple(&layer.Delay, AudioEffectType::Delay, &song.Delay) })
            {
                if (buffer->empty())
                    continue;
                if (!RunEffect(*buffer, type, *parameters, beatSeconds, rate, song.Loop, true, outError))
                    return false;
                for (size_t i = 0; i < mix.size(); ++i)
                    layer.Mix[i] += (*buffer)[i];
                std::vector<float>().swap(*buffer);
            }
            for (const MusicEffect& effect : song.Master)
                if (!effect.Bypass && effect.Type != AudioEffectType::Count && !RunEffect(layer.Mix, effect.Type, effect.Parameters, beatSeconds, rate, song.Loop, false, outError))
                    return false;
            for (size_t i = 0; i < mix.size(); ++i)
                mix[i] += layer.Mix[i];
        }

        const uint32_t rateInt = static_cast<uint32_t>(std::lround(rate));
        if (finish && song.LoudnessLufs < 0.0f)
        {
            AudioMeasurement measured = MeasureAudio(mix, 2, rateInt);
            const float target = song.LoudnessLufs + song.VolumeDb;
            float gainDb = settings.LoudnessGainDb ? *settings.LoudnessGainDb : measured.LoudnessLufs > -100.0f ? target - measured.LoudnessLufs : 0.0f;
            if (layers.size() > 1)
            {
                // One gain for all of them, so the stems still add up to the song in any combination of volumes.
                float peak = measured.PeakDb;
                for (const Layer& layer : layers)
                    peak = std::max(peak, MeasureAudio(layer.Mix, 2, rateInt).PeakDb);
                const float room = song.CeilingDb - peak;
                if (gainDb > room)
                    out.Warnings.push_back("The layers' peaks leave the song " + std::to_string(gainDb - room).substr(0, 4) + " dB under its Loudness.");
                gainDb = std::min(gainDb, room);
                for (Layer& layer : layers)
                    ApplyGainDb(layer.Mix, gainDb);
                ApplyGainDb(mix, gainDb);
            }
            else
            {
                const std::vector<float> plain = mix;
                for (int pass = 0; pass < 3; ++pass) // (the limiter takes a little loudness with the peaks: once more with that added)
                {
                    mix = plain;
                    ApplyGainDb(mix, gainDb);
                    out.LimitedDb = LimitPeaks(mix, 2, rateInt, song.CeilingDb, song.Loop);
                    measured = MeasureAudio(mix, 2, rateInt);
                    if (settings.LoudnessGainDb || out.LimitedDb <= 0.0f || std::fabs(target - measured.LoudnessLufs) < 0.05f)
                        break;
                    if (pass < 2) // (the gain that was used, for GainDb)
                        gainDb += target - measured.LoudnessLufs;
                }
                if (out.LimitedDb > 6.0f)
                    out.Warnings.push_back("The limiter takes up to " + std::to_string(out.LimitedDb).substr(0, 4) + " dB off: the Loudness is high for this song.");
            }
            out.LoudnessLufs = MeasureAudio(mix, 2, rateInt).LoudnessLufs;
            out.GainDb = gainDb;
        }
        else if (finish)
        {
            if (song.VolumeDb != 0.0f)
            {
                const float volume = AudioDSP::DbToGain(song.VolumeDb);
                for (float& sample : mix)
                    sample *= volume;
                for (Layer& layer : layers)
                    for (float& sample : layer.Mix)
                        sample *= volume;
            }
            out.GainDb = song.VolumeDb;
            if (song.SoftLimit && layers.size() == 1)
                for (float& sample : mix)
                    sample = SoftLimitSample(sample);
        }
        if (layers.size() > 1)
            for (Layer& layer : layers)
                out.Stems.push_back({ layer.Name, std::move(layer.Mix) });
        out.Interleaved = std::move(mix);
        return true;
    }

    bool RenderSong(const MusicSong& writtenSong, const MusicRenderSettings& settings, MusicRenderResult& out, std::string& outError)
    {
        out = {};
        const MusicSong song = PerformSong(writtenSong);
        const bool mixes = !settings.UnityTrackMix && HasMix(song);
        if (song.Tempo <= 0.0 || settings.SampleRate < 8000.0f)
        {
            outError = "The song needs a tempo above 0 and a sample rate of at least 8000 Hz.";
            return false;
        }
        const double rate = settings.SampleRate;
        std::vector<float> mix;
        std::vector<std::vector<float>> separate(mixes ? song.Tracks.size() : 0); // each track on its own, for MixTracks
        auto grow = [&](size_t frames)
        {
            if (mix.size() < frames * 2)
                mix.resize(frames * 2, 0.0f);
        };

        // Splits a track-level post-FX chain (Reverb, Delay, Chorus, Phaser, EQ, Filter with constant parameters) off the tail of
        // an instrument graph so RenderSong runs it ONCE on the summed track bus instead of once per note (15x-40x faster!).
        auto splitPostFxBus = [](const NodeGraph& full, NodeGraph& outVoice, NodeGraph& outBus) -> bool
        {
            auto isBusEffect = [](const std::string& type)
            {
                return type == "Reverb" || type == "Delay" || type == "Chorus" || type == "Phaser" || type == "EQ" || type == "Filter" || type == "Body";
            };
            auto findNode = [&](uint32_t id) -> const GraphNode*
            {
                for (const GraphNode& n : full.Nodes)
                    if (n.Id == id)
                        return &n;
                return nullptr;
            };

            GraphLink curL{}, curR{};
            bool hasL = false, hasR = false;
            for (const GraphLink& l : full.Links)
            {
                if (l.ToNode == full.OutputNode && l.ToPin == 0) { curL = l; hasL = true; }
                else if (l.ToNode == full.OutputNode && l.ToPin == 1) { curR = l; hasR = true; }
            }
            if (!hasL || !hasR)
                return false;

            std::vector<uint32_t> busIds;
            std::unordered_set<uint32_t> busSet;
            for (;;)
            {
                if (curL.FromNode != curR.FromNode || curL.FromPin != 0 || curR.FromPin != 1)
                    break;
                const uint32_t id = curL.FromNode;
                const GraphNode* node = findNode(id);
                if (!node || !isBusEffect(node->TypeName))
                    break;

                // Ensure nothing outside our already-hoisted bus tail reads from this node.
                const uint32_t allowedConsumer = busIds.empty() ? full.OutputNode : busIds.back();
                bool fanoutOutside = false;
                for (const GraphLink& l : full.Links)
                {
                    if (l.FromNode == id && l.ToNode != allowedConsumer)
                    {
                        fanoutOutside = true;
                        break;
                    }
                }
                if (fanoutOutside)
                    break;

                // Ensure only stereo audio inputs (pins 0, 1) are wired; no modulated control inputs (pin >= 2).
                GraphLink inL{}, inR{};
                bool hasInL = false, hasInR = false, hasControlWire = false;
                for (const GraphLink& l : full.Links)
                {
                    if (l.ToNode != id)
                        continue;
                    if (l.ToPin == 0) { inL = l; hasInL = true; }
                    else if (l.ToPin == 1) { inR = l; hasInR = true; }
                    else { hasControlWire = true; break; }
                }
                if (!hasInL || hasControlWire)
                    break;
                if (!hasInR)
                    inR = inL;

                busIds.push_back(id);
                busSet.insert(id);
                curL = inL;
                curR = inR;
            }

            if (busIds.empty())
                return false;

            // Voice graph: strip hoisted bus nodes and wire (curL, curR) straight to OutputNode pins 0 & 1.
            outVoice = full;
            outVoice.Nodes.erase(std::remove_if(outVoice.Nodes.begin(), outVoice.Nodes.end(),
                [&](const GraphNode& n) { return busSet.count(n.Id) != 0; }), outVoice.Nodes.end());
            outVoice.Links.erase(std::remove_if(outVoice.Links.begin(), outVoice.Links.end(),
                [&](const GraphLink& l)
                {
                    if (busSet.count(l.FromNode) != 0 || busSet.count(l.ToNode) != 0)
                        return true;
                    return l.ToNode == outVoice.OutputNode && (l.ToPin == 0 || l.ToPin == 1);
                }), outVoice.Links.end());
            outVoice.Links.push_back({ curL.FromNode, curL.FromPin, outVoice.OutputNode, 0 });
            outVoice.Links.push_back({ curR.FromNode, curR.FromPin, outVoice.OutputNode, 1 });

            // Bus graph: Bus Input -> hoisted FX chain (in signal order) -> Output.
            outBus = CreateEmptyAudioGraph();
            GraphNode busIn;
            busIn.Id = outBus.NextNodeId++;
            busIn.TypeName = "Bus Input";
            const uint32_t busInId = busIn.Id;
            outBus.Nodes.push_back(std::move(busIn));

            uint32_t prevId = busInId;
            for (auto it = busIds.rbegin(); it != busIds.rend(); ++it)
            {
                const GraphNode* orig = findNode(*it);
                GraphNode copy = *orig;
                copy.Id = outBus.NextNodeId++;
                const uint32_t copyId = copy.Id;
                outBus.Nodes.push_back(std::move(copy));
                outBus.Links.push_back({ prevId, 0, copyId, 0 });
                outBus.Links.push_back({ prevId, 1, copyId, 1 });
                prevId = copyId;
            }
            outBus.Links.push_back({ prevId, 0, outBus.OutputNode, 0 });
            outBus.Links.push_back({ prevId, 1, outBus.OutputNode, 1 });
            return true;
        };

        struct Instrument
        {
            std::shared_ptr<AudioGraphProgram> Program;
            std::shared_ptr<AudioGraphProgram> BusProgram;
            int32_t Frequency = -1, Velocity = -1, NoteOn = -1, NoteOff = -1;
        };
        std::map<std::string, Instrument> instruments;
        auto instrumentFor = [&](const std::string& name, size_t trackIndex, bool allowBusSplit, Instrument*& outInstrument) -> bool
        {
            // The track's own instrument has its dials and sample (a chip drum by key has none): then it is not shared with other tracks.
            const MusicTrack& track = song.Tracks[trackIndex];
            const bool own = name == track.Instrument && (!track.Dials.empty() || !track.Sample.empty());
            const std::string cacheKey = (allowBusSplit ? name : ("raw|" + name)) + (own ? "|" + std::to_string(trackIndex) : std::string());
            auto found = instruments.find(cacheKey);
            if (found == instruments.end())
            {
                NodeGraph graph;
                InstrumentSample sample;
                if (own && name == kSampler && !track.Sample.empty())
                {
                    const std::filesystem::path file = std::filesystem::path(std::u8string(track.Sample.begin(), track.Sample.end()));
                    if (!LoadInstrumentSample(file.is_absolute() ? file : song.Folder / file, sample, outError))
                        return false;
                }
                if (!(settings.ResolveInstrument && settings.ResolveInstrument(name, graph)) && !BuildInstrument(name, own ? track.Dials : InstrumentDials{}, sample, graph))
                {
                    outError = "Unknown instrument \"" + name + "\".";
                    return false;
                }
                NodeGraph voiceGraph, busGraph;
                const bool split = allowBusSplit && splitPostFxBus(graph, voiceGraph, busGraph);
                std::vector<AssetHandle> missing;
                std::string error;
                Instrument instrument;
                instrument.Program = AudioGraphProgram::Build(split ? voiceGraph : graph, missing, error);
                if (!instrument.Program)
                {
                    outError = "Instrument \"" + name + "\" does not build: " + error;
                    return false;
                }
                if (split)
                {
                    std::vector<AssetHandle> busMissing;
                    std::string busError;
                    instrument.BusProgram = AudioGraphProgram::Build(busGraph, busMissing, busError);
                    if (!instrument.BusProgram)
                    {
                        outError = "Instrument \"" + name + "\" bus does not build: " + busError;
                        return false;
                    }
                }
                instrument.Frequency = instrument.Program->FindParameter(kInstrumentFrequency);
                instrument.Velocity = instrument.Program->FindParameter(kInstrumentVelocity);
                instrument.NoteOn = instrument.Program->FindParameter(kInstrumentNoteOn);
                instrument.NoteOff = instrument.Program->FindParameter(kInstrumentNoteOff);
                if (instrument.NoteOn < 0)
                {
                    outError = "Instrument \"" + name + "\" has no \"Note On\" trigger parameter.";
                    return false;
                }
                found = instruments.emplace(cacheKey, std::move(instrument)).first;
            }
            outInstrument = &found->second;
            return true;
        };

        // The notes are rendered by several threads, a batch at a time; each thread keeps an instance per instrument.
        const uint32_t threads = settings.Threads ? settings.Threads : std::clamp(std::thread::hardware_concurrency(), 1u, 32u);
        std::vector<std::map<const Instrument*, std::unique_ptr<AudioGraphInstance>>> instances(threads);
        const auto cancelled = [&]() { return settings.Cancel && settings.Cancel->load(std::memory_order_relaxed); };
        const uint64_t toFrame = settings.ToFrame ? settings.ToFrame : std::numeric_limits<uint64_t>::max();

        uint32_t skipped = 0;
        const uint64_t stealFade = std::max<uint64_t>(1, static_cast<uint64_t>(std::llround(kStealFadeSeconds * rate)));
        for (size_t t = 0; t < song.Tracks.size(); ++t)
        {
            const MusicTrack& track = song.Tracks[t];
            if (settings.OnlyTrack >= 0 && t != static_cast<size_t>(settings.OnlyTrack))
                continue;
            if (!track.Heard() && !settings.UnityTrackMix)
                continue;
            const bool unity = settings.UnityTrackMix || mixes; // (MixTracks has the faders then)
            const float gain = unity ? 1.0f : AudioDSP::DbToGain(track.GainDb); // at or below -80 dB silent, as a fader
            const double angle = ((unity ? 0.0f : std::clamp(track.Pan, -1.0f, 1.0f)) + 1.0) * kPi / 4.0;
            const float left = gain * static_cast<float>(std::cos(angle) * std::sqrt(2.0));
            const float right = gain * static_cast<float>(std::sin(angle) * std::sqrt(2.0));

            // The voices to play: one per note (Poly, Mono), or one per phrase of overlapping notes (Legato: a note that starts
            // while the one before it is held glides that voice to its key, and the phrase ends with the last note's Note Off).
            struct Glide { uint64_t At; int32_t Key; };
            struct Plan
            {
                size_t Note = 0;          // the first note (the voice's seed, and where it is summed in the mix)
                std::string Instrument;
                uint64_t Start = 0, Off = 0;
                int32_t Key = 60;
                int32_t PrevKey = -1;     // previous note's key for universal portamento (GlideSeconds > 0)
                float Velocity = 0.8f;
                std::vector<Glide> Glides;
            };
            std::vector<Plan> plans;
            {
                std::vector<size_t> order;
                for (size_t n = 0; n < track.Notes.size(); ++n)
                    order.push_back(n);
                auto startOf = [&](const MusicNote& note) { return static_cast<uint64_t>(std::llround(std::max(0.0, song.BeatsToSeconds(note.Start)) * rate)); };
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return startOf(track.Notes[a]) < startOf(track.Notes[b]); });
                int32_t lastKey = -1;
                for (size_t n : order)
                {
                    const MusicNote& note = track.Notes[n];
                    const std::string name = track.Drums && !IsDrumKit(track.Instrument) ? ChipDrumForKey(note.Key) : track.Instrument;
                    if (name.empty())
                    {
                        ++skipped;
                        continue;
                    }
                    const uint64_t start = startOf(note);
                    const uint64_t length = std::max<uint64_t>(1, static_cast<uint64_t>(std::llround(song.BeatsToSeconds(note.Length) * rate)));
                    if (track.Mode == VoiceMode::Legato && !plans.empty() && plans.back().Instrument == name && start < plans.back().Off)
                    {
                        plans.back().Glides.push_back({ start, note.Key });
                        plans.back().Off = start + length;
                        lastKey = note.Key;
                        continue;
                    }
                    const int32_t prevKey = (!track.Drums && track.GlideSeconds > 0.001f && lastKey >= 0 && lastKey != note.Key) ? lastKey : -1;
                    plans.push_back({ n, name, start, start + length, note.Key, prevKey, std::clamp(note.Velocity, 0.0f, 1.0f), {} });
                    lastKey = note.Key;
                }
            }

            const auto leftOut = [&](const Plan& plan)
            {
                return plan.Start >= toFrame || plan.Off + static_cast<uint64_t>(settings.MaxTailSeconds * rate) <= settings.FromFrame;
            };

            // Each voice is rendered into its own buffer (whole blocks from its start), so a later note can still fade it out
            // when it takes the voice over; buffers are summed into the mix in note order once nothing can change them, which keeps
            // the sum the same, sample for sample, as summing every note in turn.
            struct Rendered
            {
                std::vector<float> Samples; // stereo, from the plan's Start
                uint64_t End = 0;           // the first frame after its sound (its last block's end, or the steal fade's end)
                bool Final = false;
            };
            std::vector<Rendered> rendered(plans.size());
            std::vector<size_t> active; // (plans sounding, in start order)
            std::vector<size_t> commitOrder(plans.size());
            for (size_t i = 0; i < plans.size(); ++i)
                commitOrder[i] = i;
            std::stable_sort(commitOrder.begin(), commitOrder.end(), [&](size_t a, size_t b) { return plans[a].Note < plans[b].Note; });
            // Resolve melodic track's instrument up front so we know whether this track uses a shared post-FX bus.
            const bool allowBusSplit = !track.Drums && !plans.empty();
            Instrument* trackInstrument = nullptr;
            if (allowBusSplit && !instrumentFor(track.Instrument, t, true, trackInstrument))
                return false;
            const bool hasBus = trackInstrument && trackInstrument->BusProgram != nullptr;
            std::vector<float> trackDry;
            auto growDry = [&](size_t frames)
            {
                if (trackDry.size() < frames * 2)
                    trackDry.resize(frames * 2, 0.0f);
            };

            // A stretch of the song (FromFrame) begins at its first note.
            uint64_t origin = 0;
            if (settings.FromFrame)
            {
                origin = settings.FromFrame;
                for (const Plan& plan : plans)
                    if (!leftOut(plan))
                        origin = std::min(origin, plan.Start);
                origin = origin / kAudioGraphBlockFrames * kAudioGraphBlockFrames;
                out.FirstFrame = origin;
            }

            size_t nextCommit = 0;
            auto commitReady = [&]()
            {
                while (nextCommit < commitOrder.size() && rendered[commitOrder[nextCommit]].Final)
                {
                    const Plan& plan = plans[commitOrder[nextCommit]];
                    Rendered& voice = rendered[commitOrder[nextCommit]];
                    const size_t frames = voice.Samples.size() / 2;
                    if (leftOut(plan))
                    {
                        ++nextCommit;
                        continue;
                    }
                    const size_t begin = static_cast<size_t>(plan.Start - origin);
                    if (hasBus)
                    {
                        growDry(begin + frames);
                        float* target = trackDry.data() + begin * 2;
                        for (size_t i = 0; i < frames; ++i)
                        {
                            target[i * 2] += voice.Samples[i * 2];
                            target[i * 2 + 1] += voice.Samples[i * 2 + 1];
                        }
                    }
                    else
                    {
                        grow(begin + frames);
                        float* target = mix.data() + begin * 2;
                        for (size_t i = 0; i < frames; ++i)
                        {
                            target[i * 2] += voice.Samples[i * 2] * left;
                            target[i * 2 + 1] += voice.Samples[i * 2 + 1] * right;
                        }
                    }
                    std::vector<float>().swap(voice.Samples);
                    ++nextCommit;
                }
            };
            const uint32_t limit = track.Mode == VoiceMode::Poly ? static_cast<uint32_t>(std::clamp(track.Voices, 1, kMaxVoices)) : 1u;
            std::vector<VoiceCandidate> candidates;

            const double trackBeatSeconds = song.BeatsToSeconds(1.0);
            const double trackLoopBeats = song.Loop ? SongEndBeats(song) : 0.0;
            std::vector<PreparedMod> pitchMods;
            if (!track.Drums)
            {
                const std::vector<double> ownOnsets = track.Modulations.empty() ? std::vector<double>{} : CollectNoteOnsets(track);
                for (size_t mIdx = 0; mIdx < track.Modulations.size(); ++mIdx)
                {
                    const MusicModulator& mod = track.Modulations[mIdx];
                    if (!mod.Bypass && mod.Target == ModTargetType::Pitch)
                    {
                        PreparedMod pm;
                        pm.Mod = &mod;
                        pm.Seed = static_cast<uint32_t>(t * 1000003u + mIdx * 7919u + 31u);
                        if (mod.Source == ModSourceType::Heart && !mod.SidechainTrack.empty())
                            pm.Onsets = CollectSidechainOnsets(song, mod.SidechainTrack);
                        else if (mod.Source == ModSourceType::Envelope)
                            pm.Onsets = ownOnsets;
                        pitchMods.push_back(std::move(pm));
                    }
                }
            }

            auto renderVoiceInto = [&](const Plan& plan, Instrument& instrument, AudioGraphInstance& voice, Rendered& buffer)
            {
                const uint64_t start = plan.Start;
                const uint64_t off = plan.Off;
                const uint64_t last = off + static_cast<uint64_t>(settings.MaxTailSeconds * rate);
                const bool useGlide = !track.Drums && track.GlideSeconds > 0.001f;
                const double glideFrames = useGlide ? std::max(1.0, static_cast<double>(track.GlideSeconds) * rate) : 0.0;
                uint64_t glideStart = start;
                float glideFromKey = (useGlide && plan.PrevKey >= 0) ? static_cast<float>(plan.PrevKey) : static_cast<float>(plan.Key);
                float glideToKey = static_cast<float>(plan.Key);
                float currentKey = glideFromKey;

                auto freqForKey = [](float key) { return 440.0f * std::exp2((key - 69.0f) / 12.0f); };
                voice.SetParameter(instrument.Frequency, freqForKey(currentKey));
                voice.SetParameter(instrument.Velocity, plan.Velocity);
                voice.FireParameter(instrument.NoteOn, 0);
                bool offSent = instrument.NoteOff < 0;
                uint32_t quietBlocks = 0;
                size_t glide = 0;
                for (uint64_t at = start; at < last; at += kAudioGraphBlockFrames)
                {
                    // Legato: the pitch moves to the next note's key in the block that holds its start.
                    while (glide < plan.Glides.size() && plan.Glides[glide].At < at + kAudioGraphBlockFrames)
                    {
                        const float nextKey = static_cast<float>(plan.Glides[glide++].Key);
                        if (useGlide)
                        {
                            glideFromKey = currentKey;
                            glideToKey = nextKey;
                            glideStart = at;
                        }
                        else
                        {
                            currentKey = nextKey;
                            voice.SetParameter(instrument.Frequency, KeyToFrequency(static_cast<int32_t>(nextKey)));
                        }
                    }
                    if (useGlide || !pitchMods.empty())
                    {
                        if (useGlide && glideFromKey != glideToKey)
                        {
                            const double progress = std::clamp(static_cast<double>(at - glideStart) / glideFrames, 0.0, 1.0);
                            currentKey = glideFromKey + (glideToKey - glideFromKey) * static_cast<float>(progress);
                        }
                        float pitchOffset = 0.0f;
                        if (!pitchMods.empty() && trackBeatSeconds > 0.0)
                        {
                            const double beat = (static_cast<double>(at) / rate) / trackBeatSeconds;
                            for (const PreparedMod& pm : pitchMods)
                            {
                                const float val = EvaluateModSource(pm, beat, trackLoopBeats);
                                const float dir = (pm.Mod->Source == ModSourceType::Heart && pm.Mod->Shape == 0) ? -val : val;
                                pitchOffset += pm.Mod->Depth * 2.0f * dir;
                            }
                        }
                        voice.SetParameter(instrument.Frequency, freqForKey(currentKey + pitchOffset));
                    }
                    if (!offSent && off < at + kAudioGraphBlockFrames)
                    {
                        voice.FireParameter(instrument.NoteOff, static_cast<uint32_t>(off - at));
                        offSent = true;
                    }
                    if (at >= toFrame || cancelled())
                        break;
                    const bool alive = voice.Process();
                    // Stopped at MaxTailSeconds while still sounding: fade the last block out instead of cutting (no click).
                    const bool forcedStop = at + kAudioGraphBlockFrames >= last;
                    float blockPeak = 0.0f;
                    const size_t base = buffer.Samples.size();
                    buffer.Samples.resize(base + kAudioGraphBlockFrames * 2);
                    float* target = buffer.Samples.data() + base;
                    for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
                    {
                        const float fade = forcedStop ? 1.0f - static_cast<float>(i + 1) / kAudioGraphBlockFrames : 1.0f;
                        const float l = voice.Left()[i] * fade, r = voice.Right()[i] * fade;
                        target[i * 2] = l;
                        target[i * 2 + 1] = r;
                        blockPeak = std::max(blockPeak, std::max(std::fabs(l), std::fabs(r)));
                    }
                    if (!alive)
                        break;
                    if (at + kAudioGraphBlockFrames > off)
                    {
                        quietBlocks = blockPeak < 1.0e-4f ? quietBlocks + 1 : 0;
                        if (quietBlocks >= 4)
                            break;
                    }
                }
                buffer.End = start + buffer.Samples.size() / 2;
            };

            std::vector<Instrument*> planInstruments(plans.size(), trackInstrument);
            const size_t batch = static_cast<size_t>(threads) * 4;
            for (size_t p = 0; p < plans.size(); ++p)
            {
                if (p % batch == 0) // the next notes, each into its own buffer (what giving way to a later note changes comes after, below)
                {
                    const size_t end = std::min(plans.size(), p + batch);
                    size_t work = 0;
                    for (size_t i = p; i < end; ++i)
                    {
                        if (leftOut(plans[i]))
                            continue;
                        ++work;
                        if (!planInstruments[i] && !instrumentFor(plans[i].Instrument, t, false, planInstruments[i]))
                            return false;
                    }
                    std::atomic<size_t> next{ p };
                    const auto renderNext = [&](uint32_t thread)
                    {
                        for (size_t i = next++; i < end && !cancelled(); i = next++)
                        {
                            if (leftOut(plans[i]))
                                continue;
                            const uint32_t seed = static_cast<uint32_t>(t * 1000003u + plans[i].Note * 7919u + 1u);
                            std::unique_ptr<AudioGraphInstance>& voice = instances[thread][planInstruments[i]];
                            if (!voice)
                                voice = std::make_unique<AudioGraphInstance>(planInstruments[i]->Program, settings.SampleRate, seed, nullptr);
                            else
                                voice->Restart(seed);
                            renderVoiceInto(plans[i], *planInstruments[i], *voice, rendered[i]);
                        }
                    };
                    std::vector<std::future<void>> others;
                    for (uint32_t thread = 1; thread < std::min<size_t>(threads, work); ++thread)
                        others.push_back(std::async(std::launch::async, renderNext, thread));
                    renderNext(0);
                    for (std::future<void>& other : others)
                        other.get();
                    if (cancelled())
                    {
                        outError = "Cancelled.";
                        return false;
                    }
                }
                const Plan& plan = plans[p];
                if (leftOut(plan))
                {
                    rendered[p].Final = true;
                    commitReady();
                    continue;
                }
                // Voices that ended before this note are done.
                for (size_t i = 0; i < active.size();)
                {
                    if (rendered[active[i]].End <= plan.Start)
                    {
                        rendered[active[i]].Final = true;
                        active.erase(active.begin() + static_cast<std::ptrdiff_t>(i));
                    }
                    else
                        ++i;
                }
                // Over the limit: a sounding voice gives way, fading out from this note's start.
                if (active.size() >= limit)
                {
                    candidates.clear();
                    for (size_t a : active)
                    {
                        int32_t key = plans[a].Key;
                        for (const Glide& glide : plans[a].Glides)
                            if (glide.At <= plan.Start)
                                key = glide.Key;
                        candidates.push_back({ key, plans[a].Off > plan.Start, static_cast<uint64_t>(a) });
                    }
                    const size_t victim = active[static_cast<size_t>(ChooseVoiceToSteal(candidates.data(), static_cast<uint32_t>(candidates.size()), plan.Key))];
                    Rendered& stolen = rendered[victim];
                    const uint64_t from = plan.Start - plans[victim].Start;
                    if (from == 0)
                    {
                        // Stolen on its very first sample (not yet audible): drop cleanly without leaking a phantom burst into bus FX.
                        stolen.Samples.clear();
                        stolen.End = plan.Start;
                    }
                    else
                    {
                        const size_t frames = stolen.Samples.size() / 2;
                        for (uint64_t i = from; i < frames; ++i)
                        {
                            const uint64_t k = i - from;
                            const float fade = k < stealFade ? 1.0f - static_cast<float>(k + 1) / static_cast<float>(stealFade) : 0.0f;
                            stolen.Samples[i * 2] *= fade;
                            stolen.Samples[i * 2 + 1] *= fade;
                        }
                        stolen.End = std::min(stolen.End, plan.Start + stealFade);
                    }
                    stolen.Final = true;
                    active.erase(std::find(active.begin(), active.end(), victim));
                    ++out.StolenVoices;
                }

                ++out.Voices;
                active.push_back(p);
                commitReady();
            }
            for (size_t a : active)
                rendered[a].Final = true;
            commitReady();

            // Run track-level post-FX bus ONCE over the summed dry track, then mix into the song buffer.
            if (hasBus && !trackDry.empty())
            {
                const size_t dryFrames = trackDry.size() / 2;
                const uint64_t maxTail = static_cast<uint64_t>(settings.MaxTailSeconds * rate);
                const uint64_t totalMax = dryFrames + maxTail;
                const uint32_t busSeed = static_cast<uint32_t>(t * 1000003u + 17u);
                AudioGraphInstance bus(trackInstrument->BusProgram, settings.SampleRate, busSeed, nullptr);
                float inL[kAudioGraphBlockFrames];
                float inR[kAudioGraphBlockFrames];
                uint32_t quietBlocks = 0;
                for (uint64_t at = 0; at < std::min(totalMax, toFrame - origin) && !cancelled(); at += kAudioGraphBlockFrames)
                {
                    for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
                    {
                        const uint64_t idx = at + i;
                        if (idx < dryFrames)
                        {
                            inL[i] = trackDry[idx * 2];
                            inR[i] = trackDry[idx * 2 + 1];
                        }
                        else
                        {
                            inL[i] = 0.0f;
                            inR[i] = 0.0f;
                        }
                    }
                    bus.SetBusInput(inL, inR);
                    const bool alive = bus.Process();
                    const bool forcedStop = at + kAudioGraphBlockFrames >= totalMax;
                    float blockPeak = 0.0f;
                    grow(static_cast<size_t>(at + kAudioGraphBlockFrames));
                    float* target = mix.data() + at * 2;
                    for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
                    {
                        const float fade = forcedStop ? 1.0f - static_cast<float>(i + 1) / kAudioGraphBlockFrames : 1.0f;
                        const float l = bus.Left()[i] * fade;
                        const float r = bus.Right()[i] * fade;
                        target[i * 2] += l * left;
                        target[i * 2 + 1] += r * right;
                        blockPeak = std::max(blockPeak, std::max(std::fabs(l), std::fabs(r)));
                    }
                    if (!alive)
                        break;
                    if (at >= dryFrames)
                    {
                        quietBlocks = blockPeak < 3.0e-5f ? quietBlocks + 1 : 0;
                        if (quietBlocks >= 4)
                            break;
                    }
                }
            }
            if (mixes)
            {
                separate[t] = std::move(mix);
                mix.clear();
            }
        }
        if (skipped)
            out.Warnings.push_back(std::to_string(skipped) + " drum notes skipped: no chip drum for their key (General MIDI keys 35 - 59 are played).");

        if (mixes)
        {
            size_t longest = 0;
            for (const std::vector<float>& track : separate)
                longest = std::max(longest, track.size() / 2);
            MusicMixSettings mixing;
            mixing.SampleRate = settings.SampleRate;
            mixing.Frames = SongFrames(song, settings.SampleRate, longest);
            mixing.Finish = settings.OnlyTrack < 0;
            std::vector<float> audio; // (one track at a time: a long song's tracks are large)
            bool effectsRan = true;
            const MusicTrackSource source = [&](size_t t) -> const std::vector<float>*
            {
                audio = std::move(separate[t]);
                if (effectsRan)
                    effectsRan = RenderTrackEffects(song, t, settings.SampleRate, mixing.Frames, audio, out.Warnings, outError);
                return effectsRan ? &audio : nullptr;
            };
            if (!MixTracks(song, source, mixing, out, outError) || !effectsRan)
                return false;
            mix = std::move(out.Interleaved);
        }

        for (float v : mix)
            if (!std::isfinite(v))
            {
                outError = "The song's sound is not a number: one of its instruments or effects runs away. Render its tracks one by one to find it.";
                return false;
            }

        if (!settings.UnityTrackMix)
            for (size_t side = 0; side < 2; ++side)
                if (side == 0 ? song.LeftCut : song.RightCut)
                {
                    for (size_t i = side; i < mix.size(); i += 2)
                        mix[i] = 0.0f;
                    for (MusicRenderResult::Stem& stem : out.Stems)
                        for (size_t i = side; i < stem.Interleaved.size(); i += 2)
                            stem.Interleaved[i] = 0.0f;
                }

        // Trim the silent end, keep a quarter second.
        size_t frames = mix.size() / 2;
        if (settings.VoicesOnly)
        {
            out.Frames = static_cast<uint32_t>(frames);
            out.Interleaved = std::move(mix);
            return true;
        }
        while (!song.Loop && frames > 0 && std::fabs(mix[frames * 2 - 2]) < 1.0e-5f && std::fabs(mix[frames * 2 - 1]) < 1.0e-5f)
            --frames;
        frames = std::min(mix.size() / 2, frames + static_cast<size_t>(rate * 0.25));
        mix.resize(frames * 2);
        for (MusicRenderResult::Stem& stem : out.Stems)
            stem.Interleaved.resize(frames * 2);
        for (float v : mix)
            out.Peak = std::max(out.Peak, std::fabs(v));
        if (out.Peak > 1.0f)
            out.Warnings.push_back("The mix peaks at " + std::to_string(20.0f * std::log10(out.Peak)).substr(0, 5) +
                                   " dB above full scale and will clip: lower the tracks' Gain (dB).");
        out.Frames = static_cast<uint32_t>(frames);
        out.Interleaved = std::move(mix);
        return true;
    }

    bool ImportMidi(const std::filesystem::path& path, MusicSong& outSong, std::string& outError)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            outError = "Cannot open " + path.string();
            return false;
        }
        std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        tml_message* first = tml_load_memory(bytes.data(), static_cast<int>(bytes.size()));
        if (!first)
        {
            outError = path.filename().string() + " is not a Standard MIDI file TinyMidiLoader can read.";
            return false;
        }

        MusicSong song;
        song.Name = path.stem().string();
        for (tml_message* m = first; m; m = m->next)
            if (m->type == TML_SET_TEMPO)
            {
                const int microseconds = tml_get_tempo_value(m);
                if (microseconds > 0)
                    song.Tempo = 60000000.0 / microseconds;
                break;
            }
        const double beatsPerMs = song.Tempo / 60000.0;

        struct HeldNote { unsigned int Time; float Velocity; };
        struct Channel { int Program = -1; std::map<int, HeldNote> Held; std::vector<MusicNote> Notes; };
        Channel channels[16];
        unsigned int end = 0;
        auto release = [&](Channel& channel, int key, unsigned int time)
        {
            const auto found = channel.Held.find(key);
            if (found == channel.Held.end())
                return;
            const double startBeats = found->second.Time * beatsPerMs;
            const double lengthBeats = std::max(1.0, static_cast<double>(time - found->second.Time)) * beatsPerMs;
            channel.Notes.push_back({ startBeats, lengthBeats, key, found->second.Velocity });
            channel.Held.erase(found);
        };
        for (tml_message* m = first; m; m = m->next)
        {
            end = std::max(end, m->time);
            Channel& channel = channels[m->channel & 15];
            const int key = static_cast<unsigned char>(m->key) & 0x7f;
            const int velocity = static_cast<unsigned char>(m->velocity) & 0x7f;
            if (m->type == TML_PROGRAM_CHANGE && channel.Program < 0)
                channel.Program = static_cast<unsigned char>(m->program) & 0x7f;
            else if (m->type == TML_NOTE_ON && velocity > 0)
            {
                release(channel, key, m->time); // a repeated key ends the one still held
                channel.Held[key] = { m->time, velocity / 127.0f };
            }
            else if (m->type == TML_NOTE_OFF || (m->type == TML_NOTE_ON && velocity == 0))
                release(channel, key, m->time);
        }
        tml_free(first);

        int melodic = 0;
        for (int c = 0; c < 16; ++c)
        {
            Channel& channel = channels[c];
            while (!channel.Held.empty())
                release(channel, channel.Held.begin()->first, end);
            if (channel.Notes.empty())
                continue;
            std::sort(channel.Notes.begin(), channel.Notes.end(), [](const MusicNote& a, const MusicNote& b) { return a.Start < b.Start; });
            MusicTrack track;
            track.Notes = std::move(channel.Notes);
            track.GainDb = -6.0f;
            const int program = std::max(channel.Program, 0);
            if (c == 9)
            {
                track.Name = "Channel 10 (drums)";
                track.Instrument = "Chip Drums";
                track.Drums = true;
            }
            else
            {
                track.Name = "Channel " + std::to_string(c + 1) + " (program " + std::to_string(program + 1) + ")";
                // General MIDI program families (1-based in the spec, 0-based here): 8-15 chromatic percussion (celesta,
                // glockenspiel ...), 32-39 bass, 72-79 pipe (flute, recorder ...), 88-95 synth pad.
                if (program >= 8 && program <= 15)
                    track.Instrument = "Glass Bell";
                else if (program >= 88 && program <= 95)
                    track.Instrument = "Soft Pad";
                else if (program >= 32 && program <= 39)
                    track.Instrument = "Triangle Bass";
                else if (program >= 72 && program <= 79)
                    track.Instrument = "Flute";
                else if (program == 80)
                    track.Instrument = "Square Lead";
                else if (program == 81)
                    track.Instrument = "Pulse 25";
                else
                    track.Instrument = (melodic++ % 2 == 0) ? "Square Lead" : "Pulse 25";
            }
            song.Tracks.push_back(std::move(track));
        }
        if (song.Tracks.empty())
        {
            outError = path.filename().string() + " has no notes.";
            return false;
        }
        outSong = std::move(song);
        return true;
    }

    bool WriteWav16(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, std::string& outError)
    {
        std::ofstream file(path, std::ios::binary);
        if (!file)
        {
            outError = "Cannot write " + path.string();
            return false;
        }
        const uint32_t dataBytes = static_cast<uint32_t>(interleaved.size() * 2);
        auto u32 = [&](uint32_t v) { file.put(char(v & 0xff)); file.put(char((v >> 8) & 0xff)); file.put(char((v >> 16) & 0xff)); file.put(char((v >> 24) & 0xff)); };
        auto u16 = [&](uint32_t v) { file.put(char(v & 0xff)); file.put(char((v >> 8) & 0xff)); };
        file.write("RIFF", 4); u32(36 + dataBytes); file.write("WAVE", 4);
        file.write("fmt ", 4); u32(16); u16(1); u16(channels); u32(sampleRate); u32(sampleRate * channels * 2); u16(channels * 2); u16(16);
        file.write("data", 4); u32(dataBytes);
        for (float v : interleaved)
        {
            const int32_t s = static_cast<int32_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
            u16(static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(s))));
        }
        if (!file)
        {
            outError = "Writing " + path.string() + " failed.";
            return false;
        }
        return true;
    }

    bool ExportMidi(const MusicSong& song, const std::filesystem::path& path, std::string& outError)
    {
        constexpr double kTicksPerBeat = 480.0;
        struct Event { uint32_t Tick; int Order; std::vector<uint8_t> Bytes; };
        std::vector<Event> events;
        const uint32_t tempo = static_cast<uint32_t>(std::lround(60000000.0 / std::max(song.Tempo, 1.0)));
        events.push_back({ 0, 0, { 0xFF, 0x51, 0x03, uint8_t(tempo >> 16), uint8_t(tempo >> 8), uint8_t(tempo) } });
        int nextChannel = 0;
        for (const MusicTrack& track : song.Tracks)
        {
            int channel = 9;
            if (!track.Drums)
            {
                if (nextChannel == 9)
                    ++nextChannel;
                if (nextChannel > 15)
                {
                    outError = "A MIDI file holds 15 instrument channels; the song has more tracks.";
                    return false;
                }
                channel = nextChannel++;
                // General MIDI programs, 0-based: 73 Flute, 33 Electric Bass (finger), 81 Lead 2 (sawtooth), 89 Pad 2 (warm),
                // 9 Glockenspiel, else 80 Lead 1 (square).
                const std::string& name = track.Instrument;
                const int program = name == "Flute" ? 73 : name == "Triangle Bass" ? 33 : name == "Pulse 25" ? 81 : name == "Soft Pad" ? 89
                                  : name == "Glass Bell" ? 9 : 80;
                events.push_back({ 0, 1, { uint8_t(0xC0 | channel), uint8_t(program) } });
            }
            for (const MusicNote& note : track.Notes)
            {
                const uint32_t on = static_cast<uint32_t>(std::lround(std::max(0.0, note.Start) * kTicksPerBeat));
                const uint32_t off = std::max(on + 1, static_cast<uint32_t>(std::lround((note.Start + note.Length) * kTicksPerBeat)));
                const uint8_t key = static_cast<uint8_t>(std::clamp(note.Key, 0, 127));
                const uint8_t velocity = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(note.Velocity * 127.0f)), 1, 127));
                events.push_back({ on, 3, { uint8_t(0x90 | channel), key, velocity } });
                events.push_back({ off, 2, { uint8_t(0x80 | channel), key, 0 } }); // offs before ons on the same tick
            }
        }
        std::stable_sort(events.begin(), events.end(), [](const Event& a, const Event& b) { return a.Tick != b.Tick ? a.Tick < b.Tick : a.Order < b.Order; });

        std::vector<uint8_t> data;
        uint32_t tick = 0;
        for (const Event& e : events)
        {
            uint32_t delta = e.Tick - tick;
            tick = e.Tick;
            uint8_t buffer[5];
            int count = 0;
            buffer[count++] = uint8_t(delta & 0x7F);
            while (delta >>= 7)
                buffer[count++] = uint8_t(0x80 | (delta & 0x7F));
            while (count)
                data.push_back(buffer[--count]);
            data.insert(data.end(), e.Bytes.begin(), e.Bytes.end());
        }
        data.insert(data.end(), { 0x00, 0xFF, 0x2F, 0x00 });

        std::ofstream file(path, std::ios::binary);
        if (!file)
        {
            outError = "Cannot write " + path.string();
            return false;
        }
        auto u32 = [&](uint32_t v) { const char b[4] = { char(v >> 24), char(v >> 16), char(v >> 8), char(v) }; file.write(b, 4); };
        auto u16 = [&](uint32_t v) { const char b[2] = { char(v >> 8), char(v) }; file.write(b, 2); };
        file.write("MThd", 4); u32(6); u16(0); u16(1); u16(static_cast<uint32_t>(kTicksPerBeat));
        file.write("MTrk", 4); u32(static_cast<uint32_t>(data.size()));
        file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        if (!file)
        {
            outError = "Writing " + path.string() + " failed.";
            return false;
        }
        return true;
    }

    std::vector<std::string> DemoSongNames() { return { "Korobeiniki", "Ode to Joy", "Nox Chip Groove", "Nox Boot" }; }

    bool MakeDemoSong(const std::string& name, MusicSong& outSong)
    {
        if (name == "Korobeiniki")
            outSong = Korobeiniki();
        else if (name == "Ode to Joy")
            outSong = OdeToJoy();
        else if (name == "Nox Chip Groove")
            outSong = ChipGroove();
        else if (name == "Nox Boot")
            outSong = NoxBoot();
        else
            return false;
        return true;
    }
}
