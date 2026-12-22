#pragma once

// What the audio graph's node files share (AudioGraphNodes.cpp, SynthNodes.cpp): describing and registering a node type, seeded
// noise, ramps, trigger order, band-limited oscillator corrections.

#include "NoxAudio/AudioDSP.h"
#include "NoxAudio/AudioGraph.h"
#include "NoxAudio/NodeType.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace NoxAudio::NodeHelpers
{
    inline constexpr uint32_t N = kAudioGraphBlockFrames;
    inline constexpr float kPi = 3.14159265358979323846f;
    inline constexpr float kTwoPi = 2.0f * kPi;

    // ---- Describing a node type -----------------------------------------------------------------------------------------

    struct PinSpec
    {
        std::string Name;
        std::string Type;
        NodeGraphValue Literal = 0.0f;
        bool HasLiteral = false;
        float Min = 0.0f, Max = 0.0f; // a slider when Max > Min
    };
    inline PinSpec A(const char* name) { return { name, "Audio" }; }
    inline PinSpec T(const char* name) { return { name, "Trigger" }; }
    inline PinSpec F(const char* name, float value, float min = 0.0f, float max = 0.0f) { return { name, "Float", value, true, min, max }; }
    inline PinSpec I(const char* name, int32_t value) { return { name, "Int", value, true }; }
    inline PinSpec B(const char* name, bool value) { return { name, "Bool", value, true }; }

    inline NodeTypeDesc Desc(const char* name, const char* category, std::vector<PinSpec> inputs, std::vector<NodePinDesc> outputs)
    {
        NodeTypeDesc desc;
        desc.TypeName = name;
        desc.Domain = kAudioGraphDomain;
        desc.Category = category;
        for (const PinSpec& pin : inputs)
        {
            desc.Inputs.push_back({ pin.Name, pin.Type });
            if (pin.HasLiteral)
                desc.DefaultProperties.emplace_back(pin.Name, pin.Literal);
            if (pin.Max > pin.Min)
                desc.PropertyRanges[pin.Name] = { pin.Min, pin.Max };
        }
        desc.Outputs = std::move(outputs);
        return desc;
    }

    inline void Option(NodeTypeDesc& desc, const char* name, std::vector<std::string> options, int32_t value = 0)
    {
        desc.DefaultProperties.emplace_back(name, value);
        desc.PropertyEnums[name] = std::move(options);
    }

    inline void Property(NodeTypeDesc& desc, const char* name, NodeGraphValue value)
    {
        desc.DefaultProperties.emplace_back(name, value);
    }

    inline void ClipProperty(NodeTypeDesc& desc, const std::string& name)
    {
        desc.DefaultProperties.emplace_back(name, uint64_t(0));
        desc.PropertyAssetTypeHints[name] = "AssetType::AudioClip";
    }

    // Registers a node: Node::State, Node::Init(State&, AudioNodeSetup&), Node::Process(AudioNodeRun&, State&).
    template <typename Node>
    inline void Register(NodeTypeDesc desc)
    {
        using State = typename Node::State;
        AudioNodeImpl impl;
        impl.StateSize = sizeof(State);
        impl.StateAlign = alignof(State);
        impl.Construct = [](void* memory) { new (memory) State(); };
        impl.Destroy = [](void* memory) { static_cast<State*>(memory)->~State(); };
        impl.Init = [](void* memory, AudioNodeSetup& setup) { Node::Init(*static_cast<State*>(memory), setup); };
        impl.Process = [](AudioNodeRun& run) { Node::Process(run, *static_cast<State*>(run.State)); };
        if constexpr (requires(State& state, AudioNodeSetup& setup) { Node::Restart(state, setup); })
            impl.Restart = [](void* memory, AudioNodeSetup& setup) { Node::Restart(*static_cast<State*>(memory), setup); };
        RegisterAudioNodeImpl(desc.TypeName, impl);
        NodeTypeRegistry::Register(std::move(desc));
    }

    struct NoState {};
    struct NoInit
    {
        template <typename S>
        static void Init(S&, AudioNodeSetup&) {}
    };

    // ---- DSP helpers ----------------------------------------------------------------------------------------------------

    // xorshift32: deterministic, cheap, good enough for audio noise and choices.
    struct Random
    {
        uint32_t Value = 0x9E3779B9u;
        void Seed(uint32_t seed) { Value = seed ? seed : 0x9E3779B9u; }
        uint32_t Next()
        {
            Value ^= Value << 13;
            Value ^= Value >> 17;
            Value ^= Value << 5;
            return Value;
        }
        float Unit() { return static_cast<float>(Next() >> 8) * (1.0f / 16777216.0f); } // [0, 1)
        float Bipolar() { return Unit() * 2.0f - 1.0f; }                               // [-1, 1)
    };

    inline uint32_t SeedOf(AudioNodeSetup& setup)
    {
        const int32_t seed = setup.Int("Seed", -1);
        return seed >= 0 ? static_cast<uint32_t>(seed) * 2654435761u + 12345u : setup.VoiceSeed();
    }

    // A control value applied to audio, ramped from its last block's value.
    struct Ramp
    {
        float Previous = 0.0f;
        bool Started = false;
        // Per-frame step from the last value to `target`; `outStart` the first frame's value.
        float Begin(float target, float& outStart)
        {
            if (!Started)
            {
                Previous = target;
                Started = true;
            }
            outStart = Previous;
            const float step = (target - Previous) / static_cast<float>(N);
            Previous = target;
            return step;
        }
    };

    using AudioDSP::DbToLinear;
    using AudioDSP::LinearToDb;
    inline float SemitonesToRatio(float semitones) { return std::exp2(semitones / 12.0f); }

    // The two triggers' events in order (Stop before Play at the same frame, so a Stop + Play retriggers).
    struct Event
    {
        uint32_t Frame;
        uint8_t Kind; // 0 = first trigger list, 1 = second
    };
    inline uint32_t MergeEvents(const AudioTriggers& first, const AudioTriggers& second, Event* out)
    {
        uint32_t count = 0;
        for (uint32_t i = 0; i < first.Count; ++i)
            out[count++] = { first.Offsets[i], 0 };
        for (uint32_t i = 0; i < second.Count; ++i)
            out[count++] = { second.Offsets[i], 1 };
        std::sort(out, out + count, [](const Event& a, const Event& b) { return a.Frame != b.Frame ? a.Frame < b.Frame : a.Kind > b.Kind; });
        return count;
    }

    using AudioDSP::Biquad;
    using AudioDSP::BiquadType;
    using AudioDSP::FrequencyRamp;
    using AudioDSP::kCoefficientStep;

    // PolyBLEP / PolyBLAMP residuals (Valimaki et al.): the band-limiting corrections for a step / a corner at phase 0.
    inline float PolyBlep(float t, float dt)
    {
        if (t < dt) { t /= dt; return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
        return 0.0f;
    }
    inline float PolyBlamp(float t, float dt)
    {
        if (t < dt) { t = t / dt - 1.0f; return -(1.0f / 3.0f) * t * t * t; }
        if (t > 1.0f - dt) { t = (t - 1.0f) / dt + 1.0f; return (1.0f / 3.0f) * t * t * t; }
        return 0.0f;
    }
}
