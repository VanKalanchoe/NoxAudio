#pragma once

// Every instrument a song can name, in one list: NoxAudio's own (BuiltInInstrumentNames, Music.h) and the ones made for Nox Studio,
// each with the dials that shape it. A song keeps the dials that are not at their defaults (MusicTrack::Dials), so a track sounds the
// same in Nox Studio, in noxsound and in a game.

#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "NoxAudio/NodeGraph.h"

namespace NoxAudio
{
    inline constexpr const char* kChipDrumKit = "Chip Drums"; // the chip drums by key (ChipDrumForKey)
    inline constexpr const char* kSampler = "Sampler";        // plays the track's Sample

    struct InstrumentDial
    {
        std::string Short;       // its name in a song file, and on a graph node ("Bass", "Attack", ...)
        std::string Label;
        std::string Description;
        std::string NodeType;    // the graph node and input it sets (empty: the instrument's builder uses it)
        std::string Pin;
        std::string Unit;        // "dB", "Hz", "s", "ms", "st", "ct", "%", ""
        float Min = 0.0f;
        float Max = 1.0f;
        float Default = 0.0f;
        bool Logarithmic = false; // (a frequency: a dial turns it by octaves)
        std::vector<std::string> Options; // a choice: the value is an index
    };

    struct InstrumentInfo
    {
        std::string Name;
        std::string Category;
        std::string HowItSounds;
        std::string Nodes;
        bool Drums = false; // its notes pick drums by their keys
        std::vector<InstrumentDial> Dials;
    };

    // (made on the first call from the node types: after RegisterAudioGraphNodeTypes)
    const std::vector<InstrumentInfo>& InstrumentList();
    const InstrumentInfo* FindInstrument(const std::string& name); // nullptr: no such instrument
    int32_t FindInstrumentDial(const InstrumentInfo& instrument, const std::string& name); // -1: no such dial

    // A decoded sample for the Sampler, registered as an audio clip.
    struct InstrumentSample
    {
        uint64_t Clip = 0;
        float LoopStart = 0.0f; // seconds
        bool HasLoop = false;   // the file says that it loops (.vag)
    };
    // .wav, .flac, .ogg, .mp3 or .vag. Decoded once and kept until the file changes; safe from any thread.
    bool LoadInstrumentSample(const std::filesystem::path& path, InstrumentSample& outSample, std::string& outError);

    // The instrument's graph with these dials (the others at their defaults: with none, exactly the graph MakeBuiltInInstrument gives
    // for its instruments). False when there is no instrument of that name.
    using InstrumentDials = std::vector<std::pair<std::string, float>>;
    bool BuildInstrument(const std::string& name, const InstrumentDials& dials, const InstrumentSample& sample, NodeGraph& outGraph);
}
