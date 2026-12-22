#include "NoxAudio/SongFile.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <vector>

#include <yaml-cpp/yaml.h>

namespace NoxAudio
{
    namespace
    {
        // Thrown while reading, caught by ParseSong: the message says where.
        struct SongError : std::runtime_error { using std::runtime_error::runtime_error; };
        [[noreturn]] void Fail(const std::string& where, const std::string& what) { throw SongError(where.empty() ? what : where + ": " + what); }

        constexpr std::pair<const char*, int32_t> kDrumNames[] = {
            { "kick", 36 }, { "snare", 38 }, { "rim", 37 }, { "clap", 39 }, { "hat", 42 }, { "openhat", 46 }, { "lowtom", 45 }, { "midtom", 47 },
            { "hightom", 50 }, { "crash", 49 }, { "ride", 51 }, { "shaker", 70 }, { "tambourine", 54 }, { "cowbell", 56 }, { "lowconga", 64 },
            { "highconga", 63 }, { "woodblock", 76 }, { "triangle", 81 }
        };

        double Number(const std::string& text, const std::string& where)
        {
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            if (text.empty() || *end != 0 || !std::isfinite(value))
                Fail(where, "'" + text + "' is not a number");
            return value;
        }
        template <typename T>
        T Get(const YAML::Node& node, const std::string& where)
        {
            try { return node.as<T>(); }
            catch (const YAML::Exception&) { Fail(where, "the value cannot be read"); }
        }
        template <typename T>
        void Read(const YAML::Node& map, const char* key, T& value, const std::string& where)
        {
            if (const YAML::Node node = map[key])
                value = Get<T>(node, where + (where.empty() ? "" : " > ") + key);
        }
        // A key nobody reads is a typing mistake, not a setting: say so.
        void CheckKeys(const YAML::Node& map, std::initializer_list<const char*> known, const std::string& where)
        {
            if (!map.IsMap())
                Fail(where, "a list of 'Name: value' lines is expected");
            for (const auto& entry : map)
            {
                const std::string key = Get<std::string>(entry.first, where);
                if (std::none_of(known.begin(), known.end(), [&](const char* name) { return key == name; }))
                    Fail(where, "there is no setting '" + key + "'");
            }
        }

        // Words apart by white space; a [chord] with its suffix stays one.
        std::vector<std::string> Words(const std::string& text)
        {
            std::vector<std::string> words;
            std::string word;
            int depth = 0;
            for (char c : text)
            {
                if (c == '[')
                    ++depth;
                else if (c == ']')
                    --depth;
                if (std::isspace(static_cast<unsigned char>(c)) && depth == 0)
                {
                    if (!word.empty())
                        words.push_back(std::move(word));
                    word.clear();
                    continue;
                }
                if (c == '|' && depth == 0)
                {
                    if (!word.empty())
                        words.push_back(std::move(word));
                    words.push_back("|");
                    word.clear();
                    continue;
                }
                word += c;
            }
            if (!word.empty())
                words.push_back(std::move(word));
            return words;
        }

        // A letter with accidentals at `at`: 0 (C) .. 11, -1 when there is none.
        int32_t PitchClass(const std::string& word, size_t& at)
        {
            constexpr int32_t kLetters[7] = { 9, 11, 0, 2, 4, 5, 7 };
            if (at >= word.size() || word[at] < 'A' || word[at] > 'G')
                return -1;
            int32_t key = kLetters[word[at++] - 'A'];
            for (; at < word.size() && (word[at] == '#' || word[at] == 'b'); ++at)
                key += word[at] == '#' ? 1 : -1;
            return key;
        }
        int32_t Key(const std::string& word, int32_t& octave, const std::string& where)
        {
            size_t at = 0;
            const int32_t pitch = PitchClass(word, at);
            if (pitch < 0)
                Fail(where, "'" + word + "' is not a note");
            if (at < word.size())
                octave = static_cast<int32_t>(Number(word.substr(at), where));
            return std::clamp((octave + 1) * 12 + pitch, 0, 127);
        }

        // "word:length!velocity": the suffixes taken off.
        struct Suffixes { double Length = -1.0; float Velocity = -1.0f; };
        Suffixes TakeSuffixes(std::string& word, const std::string& where)
        {
            Suffixes out;
            const size_t bracket = word.rfind(']');
            for (size_t at; (at = word.find_last_of(":!")) != std::string::npos && at > 0 && (bracket == std::string::npos || at > bracket);)
            {
                const double value = Number(word.substr(at + 1), where);
                if (word[at] == ':')
                    out.Length = value;
                else
                    out.Velocity = static_cast<float>(value);
                word.resize(at);
            }
            if (out.Length == 0.0 || (out.Length < 0.0 && out.Length != -1.0))
                Fail(where, "a length is above 0");
            return out;
        }

        struct Chord
        {
            double Start = 0.0, Length = 4.0;
            int32_t Root = 0, Bass = 0;
            std::vector<int32_t> Tones; // semitones over the root
        };
        std::vector<Chord> ParseChords(const std::string& text, double bar, const std::string& where)
        {
            static const std::map<std::string, std::vector<int32_t>> kQualities = {
                { "", { 0, 4, 7 } }, { "m", { 0, 3, 7 } }, { "7", { 0, 4, 7, 10 } }, { "maj7", { 0, 4, 7, 11 } }, { "m7", { 0, 3, 7, 10 } },
                { "6", { 0, 4, 7, 9 } }, { "m6", { 0, 3, 7, 9 } }, { "9", { 0, 4, 10, 14 } }, { "m9", { 0, 3, 10, 14 } }, { "maj9", { 0, 4, 11, 14 } },
                { "add9", { 0, 4, 7, 14 } }, { "madd9", { 0, 3, 7, 14 } }, { "sus2", { 0, 2, 7 } }, { "sus4", { 0, 5, 7 } }, { "7sus4", { 0, 5, 7, 10 } },
                { "dim", { 0, 3, 6 } }, { "dim7", { 0, 3, 6, 9 } }, { "m7b5", { 0, 3, 6, 10 } }, { "aug", { 0, 4, 8 } }, { "5", { 0, 7 } }
            };
            std::vector<Chord> chords;
            double at = 0.0, length = bar;
            for (std::string word : Words(text))
            {
                if (word == "|")
                    continue;
                const std::string whole = word;
                const Suffixes suffixes = TakeSuffixes(word, where);
                if (suffixes.Length > 0.0)
                    length = suffixes.Length;
                Chord chord;
                chord.Start = at;
                chord.Length = length;
                size_t index = 0;
                chord.Root = PitchClass(word, index);
                if (chord.Root < 0)
                    Fail(where, "'" + whole + "' is not a chord");
                chord.Root = (chord.Root + 12) % 12;
                chord.Bass = chord.Root;
                std::string quality = word.substr(index);
                if (const size_t slash = quality.find('/'); slash != std::string::npos)
                {
                    size_t bassAt = slash + 1;
                    const int32_t bass = PitchClass(quality, bassAt);
                    if (bass < 0 || bassAt != quality.size())
                        Fail(where, "'" + whole + "' has no bass note after its '/'");
                    chord.Bass = (bass + 12) % 12;
                    quality.resize(slash);
                }
                const auto found = kQualities.find(quality);
                if (found == kQualities.end())
                    Fail(where, "'" + whole + "' is not a chord this reads");
                chord.Tones = found->second;
                chords.push_back(std::move(chord));
                at += length;
            }
            if (chords.empty())
                Fail(where, "no chords");
            return chords;
        }

        struct Pattern
        {
            std::vector<MusicNote> Notes;
            double Length = 0.0;
        };

        void CheckBar(double at, double bar, const std::string& where)
        {
            const double bars = at / bar;
            if (std::fabs(bars - std::round(bars)) > 1e-4)
            {
                char text[96];
                std::snprintf(text, sizeof(text), "the '|' after beat %g is not on a bar line (bar %g)", at, std::floor(bars) + 1.0);
                Fail(where, text);
            }
        }

        Pattern ParseMelody(const std::string& text, double bar, const std::string& where)
        {
            Pattern pattern;
            double length = 1.0;
            int32_t octave = 4;
            size_t chordStart = 0; // (the notes "~" holds on)
            for (std::string word : Words(text))
            {
                if (word == "|")
                {
                    CheckBar(pattern.Length, bar, where);
                    continue;
                }
                const Suffixes suffixes = TakeSuffixes(word, where);
                if (suffixes.Length > 0.0)
                    length = suffixes.Length;
                const float velocity = suffixes.Velocity >= 0.0f ? suffixes.Velocity : 0.8f;
                if (word == "~")
                {
                    if (chordStart >= pattern.Notes.size())
                        Fail(where, "'~' has no note before it");
                    for (size_t i = chordStart; i < pattern.Notes.size(); ++i)
                        pattern.Notes[i].Length += length;
                }
                else if (word == "-")
                    chordStart = pattern.Notes.size();
                else
                {
                    chordStart = pattern.Notes.size();
                    std::vector<std::string> keys = { word };
                    if (word.front() == '[')
                    {
                        if (word.back() != ']' || word.size() < 3)
                            Fail(where, "'" + word + "' is not closed");
                        keys = Words(word.substr(1, word.size() - 2));
                    }
                    for (const std::string& key : keys)
                        pattern.Notes.push_back({ pattern.Length, length, Key(key, octave, where), velocity });
                }
                pattern.Length += length;
            }
            return pattern;
        }

        Pattern ParseSteps(const std::vector<Chord>& chords, const std::string& steps, double stepLength, int32_t low, const std::string& where)
        {
            struct Step { std::string Word; double Length; float Velocity; };
            std::vector<Step> parsed;
            for (std::string word : Words(steps))
            {
                if (word == "|")
                    continue;
                const Suffixes suffixes = TakeSuffixes(word, where);
                if (suffixes.Length > 0.0)
                    stepLength = suffixes.Length;
                parsed.push_back({ word, stepLength, suffixes.Velocity >= 0.0f ? suffixes.Velocity : 0.8f });
            }
            if (parsed.empty())
                Fail(where, "no steps");
            Pattern pattern;
            const double end = chords.back().Start + chords.back().Length;
            size_t current = 0, held = 0;
            for (size_t i = 0; pattern.Length < end - 1e-6; ++i)
            {
                const Step& step = parsed[i % parsed.size()];
                while (current + 1 < chords.size() && chords[current + 1].Start <= pattern.Length + 1e-6)
                    ++current;
                const Chord& chord = chords[current];
                const double length = std::min(step.Length, end - pattern.Length);
                auto from = [&](int32_t pitch) { return low + ((pitch - low) % 12 + 12) % 12; }; // the first such key at or over Low
                std::vector<int32_t> tones;
                for (int32_t tone : chord.Tones)
                    tones.push_back(from(chord.Root + tone));
                std::sort(tones.begin(), tones.end());
                std::string word = step.Word;
                int32_t shift = 0;
                for (; !word.empty() && (word.back() == '\'' || word.back() == ','); word.pop_back())
                    shift += word.back() == '\'' ? 12 : -12;
                std::vector<int32_t> keys;
                if (word == "~")
                {
                    if (held >= pattern.Notes.size())
                        Fail(where, "'~' has no note before it");
                    for (size_t n = held; n < pattern.Notes.size(); ++n)
                        pattern.Notes[n].Length += length;
                }
                else if (word == "*")
                    keys = tones;
                else if (word == "R")
                    keys = { from(chord.Bass) };
                else if (word == "F")
                    keys = { from(chord.Root + (chord.Tones.size() > 2 ? chord.Tones[2] == 14 ? 7 : chord.Tones[2] : 7)) };
                else if (word != "-")
                {
                    const int32_t number = static_cast<int32_t>(Number(word, where)) - 1;
                    if (number < 0 || number > 20)
                        Fail(where, "a chord step is 1 or more, not '" + word + "'");
                    keys = { tones[static_cast<size_t>(number) % tones.size()] + 12 * (number / static_cast<int32_t>(tones.size())) };
                }
                if (word != "~")
                    held = pattern.Notes.size();
                for (int32_t key : keys)
                    pattern.Notes.push_back({ pattern.Length, length, std::clamp(key + shift, 0, 127), step.Velocity });
                pattern.Length += length;
            }
            return pattern;
        }

        Pattern ParseDrums(const YAML::Node& map, const std::string& where)
        {
            Pattern pattern;
            double grid = 0.25;
            Read(map, "Grid", grid, where);
            if (!(grid > 0.0))
                Fail(where, "Grid is above 0");
            for (const auto& entry : map)
            {
                const std::string name = Get<std::string>(entry.first, where);
                if (name == "Grid")
                    continue;
                const int32_t key = DrumKeyFromName(name);
                if (key < 0)
                    Fail(where, "there is no drum '" + name + "'");
                double at = 0.0;
                for (char c : Get<std::string>(entry.second, where + " > " + name))
                {
                    if (std::isspace(static_cast<unsigned char>(c)) || c == '|')
                        continue;
                    const float velocity = c == 'X' ? 1.0f : c == 'x' ? 0.8f : c == 'o' ? 0.55f : c == 'g' ? 0.3f : 0.0f;
                    if (velocity <= 0.0f && c != '.' && c != '-')
                        Fail(where + " > " + name, std::string("'") + c + "' is not one of x X o g .");
                    if (velocity > 0.0f)
                        pattern.Notes.push_back({ at, grid, key, velocity });
                    at += grid;
                }
                if (pattern.Length > 0.0 && std::fabs(at - pattern.Length) > 1e-6)
                    Fail(where + " > " + name, "this row is not as long as the ones before it");
                pattern.Length = at;
            }
            return pattern;
        }

        std::vector<std::pair<std::string, float>> ParseParameters(const YAML::Node& map, AudioEffectType type, const std::string& where)
        {
            std::vector<std::pair<std::string, float>> out;
            if (!map || map.IsNull())
                return out;
            if (!map.IsMap())
                Fail(where, "a list of 'Name: value' lines is expected");
            for (const auto& entry : map)
            {
                const std::string name = Get<std::string>(entry.first, where);
                if (type == AudioEffectType::Delay && name == "Beats")
                {
                    out.emplace_back(name, Get<float>(entry.second, where + " > " + name));
                    continue;
                }
                const int32_t index = FindAudioEffectParameter(type, name);
                if (index < 0)
                    Fail(where, "the " + std::string(AudioEffectTypeToString(type)) + " effect has no parameter '" + name + "'");
                const std::vector<std::string>& options = GetAudioEffectInfo(type).Parameters[static_cast<size_t>(index)].Options;
                const std::string value = Get<std::string>(entry.second, where + " > " + name);
                const auto option = std::find(options.begin(), options.end(), value);
                out.emplace_back(name, option != options.end() ? static_cast<float>(option - options.begin())
                                                               : static_cast<float>(Number(value, where + " > " + name)));
            }
            return out;
        }
        std::vector<MusicEffect> ParseEffects(const YAML::Node& list, const std::string& where)
        {
            std::vector<MusicEffect> effects;
            if (!list)
                return effects;
            if (!list.IsSequence())
                Fail(where, "a list of effects is expected");
            for (const YAML::Node& item : list)
            {
                const bool plain = item.IsScalar();
                if (!plain && !(item.IsMap() && item.size() == 1))
                    Fail(where, "an effect is its name and its settings: '- Chorus: { Rate: 0.6 }'");
                const std::string name = plain ? item.as<std::string>() : Get<std::string>(item.begin()->first, where);
                MusicEffect effect;
                effect.Type = AudioEffectTypeFromString(name);
                if (AudioEffectTypeToString(effect.Type) != name || effect.Type == AudioEffectType::ConvolutionReverb || effect.Type == AudioEffectType::AcousticReverb)
                    Fail(where, "a song has no effect '" + name + "'");
                if (!plain)
                    effect.Parameters = ParseParameters(item.begin()->second, effect.Type, where + " > " + name);
                effects.push_back(std::move(effect));
            }
            return effects;
        }

        struct Playing { double End = 0.0; bool Fills = false; };

        // Puts a track's Play line into notes. `songEnd` is what a "*" fills up to; Fills says it needs to know it.
        Playing Arrange(const std::string& play, const std::map<std::string, Pattern>& patterns, double songEnd, float trackVelocity, int32_t transpose,
                        double gate, std::vector<MusicNote>& notes, const std::string& where)
        {
            Playing out;
            for (std::string word : Words(play))
            {
                if (word == "|")
                    continue;
                const std::string whole = word;
                float velocity = trackVelocity;
                int32_t shift = transpose;
                double times = 1.0, rest = -1.0;
                bool fill = false;
                // the suffixes, from the last one on
                for (size_t at; (at = word.find_last_of("*+!:")) != std::string::npos && at > 0;)
                {
                    const std::string value = word.substr(at + 1);
                    switch (word[at])
                    {
                    case '*':
                        if (value.empty())
                            fill = true;
                        else
                            times = Number(value, where);
                        break;
                    case '+': shift += static_cast<int32_t>(Number(value, where)); break;
                    case '!': velocity *= static_cast<float>(Number(value, where)); break;
                    default: rest = Number(value, where); break;
                    }
                    word.resize(at);
                }
                if (word == "rest")
                {
                    if (rest < 0.0)
                        Fail(where, "a rest has its beats: rest:8");
                    out.End += rest;
                    continue;
                }
                const auto found = patterns.find(word);
                if (found == patterns.end())
                    Fail(where, "there is no pattern '" + word + "' ('" + whole + "')");
                const Pattern& pattern = found->second;
                if (!(pattern.Length > 0.0))
                    Fail(where, "the pattern '" + word + "' is empty");
                if (fill)
                {
                    out.Fills = true;
                    times = std::max(0.0, std::ceil((songEnd - out.End) / pattern.Length - 1e-6));
                }
                for (int64_t i = 0; i < std::llround(times); ++i)
                {
                    for (const MusicNote& note : pattern.Notes)
                    {
                        MusicNote placed = note;
                        placed.Start += out.End;
                        if (fill && placed.Start >= songEnd - 1e-6)
                            continue;
                        placed.Length = std::max(note.Length * gate, 0.01);
                        placed.Key = std::clamp(note.Key + shift, 0, 127);
                        placed.Velocity = std::clamp(note.Velocity * velocity, 0.0f, 1.0f);
                        notes.push_back(placed);
                    }
                    out.End += pattern.Length;
                }
            }
            return out;
        }

        void Parse(const std::string& text, MusicSong& song)
        {
            YAML::Node root;
            try { root = YAML::Load(text); }
            catch (const YAML::Exception& e) { Fail("", std::string("not valid YAML: ") + e.what()); }
            CheckKeys(root, { "Song", "Tempo", "Meter", "Swing", "SwingGrid", "Humanize", "Loop", "Length", "Loudness", "Ceiling", "Reverb", "Delay", "Master",
                              "Chords", "Patterns", "Tracks" }, "");
            Read(root, "Song", song.Name, "");
            Read(root, "Tempo", song.Tempo, "");
            Read(root, "Meter", song.BeatsPerBar, "");
            Read(root, "Swing", song.Swing, "");
            Read(root, "SwingGrid", song.SwingGrid, "");
            Read(root, "Loop", song.Loop, "");
            Read(root, "Length", song.LoopBeats, "");
            Read(root, "Loudness", song.LoudnessLufs, "");
            Read(root, "Ceiling", song.CeilingDb, "");
            if (!(song.Tempo >= 1.0) || !(song.BeatsPerBar > 0.0) || !(song.SwingGrid > 0.0) || song.LoopBeats < 0.0)
                Fail("", "Tempo, Meter and SwingGrid are above 0");
            if (const YAML::Node humanize = root["Humanize"])
            {
                CheckKeys(humanize, { "Time", "Velocity", "Seed" }, "Humanize");
                Read(humanize, "Time", song.HumanizeMs, "Humanize");
                Read(humanize, "Velocity", song.HumanizeVelocity, "Humanize");
                Read(humanize, "Seed", song.HumanizeSeed, "Humanize");
            }
            song.Reverb = ParseParameters(root["Reverb"], AudioEffectType::Reverb, "Reverb");
            song.Delay = ParseParameters(root["Delay"], AudioEffectType::Delay, "Delay");
            song.Master = ParseEffects(root["Master"], "Master");

            std::map<std::string, std::vector<Chord>> chords;
            if (const YAML::Node list = root["Chords"])
                for (const auto& entry : list)
                {
                    const std::string name = Get<std::string>(entry.first, "Chords");
                    chords[name] = ParseChords(Get<std::string>(entry.second, "Chords > " + name), song.BeatsPerBar, "Chords > " + name);
                }
            std::map<std::string, Pattern> patterns;
            if (const YAML::Node list = root["Patterns"])
                for (const auto& entry : list)
                {
                    const std::string name = Get<std::string>(entry.first, "Patterns");
                    const std::string where = "Patterns > " + name;
                    const YAML::Node& node = entry.second;
                    if (node.IsScalar())
                        patterns[name] = ParseMelody(node.as<std::string>(), song.BeatsPerBar, where);
                    else if (node.IsMap() && node["Chords"])
                    {
                        CheckKeys(node, { "Chords", "Steps", "Length", "Low" }, where);
                        const std::string which = Get<std::string>(node["Chords"], where);
                        const auto found = chords.find(which);
                        std::string steps = "*", low = "C4";
                        double length = song.BeatsPerBar;
                        int32_t octave = 4;
                        Read(node, "Steps", steps, where);
                        Read(node, "Length", length, where);
                        Read(node, "Low", low, where);
                        if (!(length > 0.0))
                            Fail(where, "Length is above 0");
                        patterns[name] = ParseSteps(found != chords.end() ? found->second : ParseChords(which, song.BeatsPerBar, where), steps, length,
                                                    Key(low, octave, where), where);
                    }
                    else if (node.IsMap())
                        patterns[name] = ParseDrums(node, where);
                    else
                        Fail(where, "a pattern is notes, chords with steps, or drums");
                }

            const YAML::Node tracks = root["Tracks"];
            if (!tracks || !tracks.IsSequence() || tracks.size() == 0)
                Fail("Tracks", "a song has at least one track");
            std::vector<std::string> plays;
            struct TrackPlay { float Velocity = 1.0f; int32_t Transpose = 0; double Gate = 0.95; };
            std::vector<TrackPlay> how;
            for (const YAML::Node& node : tracks)
            {
                MusicTrack track;
                std::string where = "Tracks > " + std::to_string(song.Tracks.size() + 1);
                if (node.IsMap())
                    Read(node, "Name", track.Name, where);
                if (!track.Name.empty())
                    where = "Tracks > " + track.Name;
                CheckKeys(node, { "Name", "Instrument", "Volume", "Pan", "Layer", "Reverb", "Delay", "Duck", "Fade", "Effects", "Play", "Notes", "Transpose", "Gate",
                                  "Velocity", "Voices", "Mode", "Mute", "Drums" }, where);
                Read(node, "Instrument", track.Instrument, where);
                Read(node, "Volume", track.GainDb, where);
                Read(node, "Pan", track.Pan, where);
                Read(node, "Layer", track.Layer, where);
                Read(node, "Reverb", track.ReverbSendDb, where);
                Read(node, "Delay", track.DelaySendDb, where);
                Read(node, "Voices", track.Voices, where);
                Read(node, "Mute", track.Mute, where);
                track.Drums = track.Instrument == "Chip Drums" || IsDrumKit(track.Instrument);
                Read(node, "Drums", track.Drums, where);
                if (const YAML::Node mode = node["Mode"])
                {
                    const std::string name = Get<std::string>(mode, where);
                    bool known = false;
                    for (VoiceMode candidate : { VoiceMode::Poly, VoiceMode::Mono, VoiceMode::Legato })
                        if (name == VoiceModeName(candidate))
                        {
                            track.Mode = candidate;
                            known = true;
                        }
                    if (!known)
                        Fail(where + " > Mode", "it is Poly, Mono or Legato");
                }
                if (const YAML::Node duck = node["Duck"])
                {
                    const std::string at = where + " > Duck";
                    CheckKeys(duck, { "By", "Drum", "Amount", "Beats" }, at);
                    Read(duck, "By", track.DuckBy, at);
                    Read(duck, "Amount", track.DuckDb, at);
                    Read(duck, "Beats", track.DuckBeats, at);
                    if (duck["Drum"])
                    {
                        const std::string drum = Get<std::string>(duck["Drum"], at);
                        track.DuckKey = DrumKeyFromName(drum);
                        if (track.DuckKey < 0)
                            Fail(at, "there is no drum '" + drum + "'");
                    }
                }
                if (const YAML::Node fade = node["Fade"])
                    for (const std::string& word : Words(Get<std::string>(fade, where + " > Fade")))
                    {
                        const size_t colon = word.find(':');
                        if (colon == std::string::npos)
                            Fail(where + " > Fade", "'" + word + "' is not beat:dB");
                        track.Fade.push_back({ Number(word.substr(0, colon), where + " > Fade"), static_cast<float>(Number(word.substr(colon + 1), where + " > Fade")) });
                        if (track.Fade.size() > 1 && track.Fade[track.Fade.size() - 2].Beat > track.Fade.back().Beat)
                            Fail(where + " > Fade", "the beats go up");
                    }
                track.Effects = ParseEffects(node["Effects"], where + " > Effects");
                TrackPlay play;
                Read(node, "Velocity", play.Velocity, where);
                Read(node, "Transpose", play.Transpose, where);
                Read(node, "Gate", play.Gate, where);
                std::string line, notes;
                Read(node, "Play", line, where);
                Read(node, "Notes", notes, where);
                std::string error;
                if (!notes.empty() && !ParseNoteClipText(notes, track.Notes, error))
                    Fail(where + " > Notes", error);
                if (!notes.empty() && !line.empty())
                    Fail(where, "either Play or Notes");
                plays.push_back(line);
                how.push_back(play);
                song.Tracks.push_back(std::move(track));
            }
            for (const MusicTrack& track : song.Tracks)
                if (!track.DuckBy.empty() && std::none_of(song.Tracks.begin(), song.Tracks.end(), [&](const MusicTrack& other) { return other.Name == track.DuckBy; }))
                    Fail("Tracks > " + track.Name + " > Duck", "there is no track '" + track.DuckBy + "'");

            // The song is as long as its longest track; then the ones that play on ("beat*") fill up to there.
            double length = song.LoopBeats;
            for (size_t i = 0; i < plays.size(); ++i)
            {
                std::vector<MusicNote> notes;
                length = std::max(length, Arrange(plays[i], patterns, 0.0, 1.0f, 0, 1.0, notes, "Tracks > " + song.Tracks[i].Name + " > Play").End);
            }
            for (size_t i = 0; i < plays.size(); ++i)
                if (!plays[i].empty())
                    Arrange(plays[i], patterns, length, how[i].Velocity, how[i].Transpose, how[i].Gate, song.Tracks[i].Notes, "Tracks > " + song.Tracks[i].Name + " > Play");
            // In the order a Note Clip has: what a performance does to a note does not depend on how the song was written down.
            for (MusicTrack& track : song.Tracks)
                std::stable_sort(track.Notes.begin(), track.Notes.end(), [](const MusicNote& a, const MusicNote& b) { return a.Start < b.Start; });
            if (song.LoopBeats <= 0.0)
                song.LoopBeats = std::ceil(std::max(length, song.LengthBeats()) / song.BeatsPerBar - 1e-6) * song.BeatsPerBar;
        }

        std::string NumberText(double value)
        {
            for (int digits = 6; digits <= 17; ++digits) // (the shortest that reads back the same)
            {
                char text[40];
                std::snprintf(text, sizeof(text), "%.*g", digits, value);
                if (std::strtod(text, nullptr) == value || (digits >= 9 && static_cast<float>(std::strtod(text, nullptr)) == static_cast<float>(value) &&
                                                            value == static_cast<double>(static_cast<float>(value))))
                    return text;
            }
            return "0";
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
        void Emit(YAML::Emitter& out, const std::vector<std::pair<std::string, float>>& parameters, AudioEffectType type)
        {
            out << YAML::Flow << YAML::BeginMap;
            for (const auto& [name, value] : parameters)
            {
                const int32_t index = FindAudioEffectParameter(type, name);
                const std::vector<std::string>* options = index >= 0 ? &GetAudioEffectInfo(type).Parameters[static_cast<size_t>(index)].Options : nullptr;
                out << YAML::Key << name << YAML::Value;
                if (options && value >= 0.0f && static_cast<size_t>(value) < options->size())
                    out << (*options)[static_cast<size_t>(value)];
                else
                    out << FloatText(value);
            }
            out << YAML::EndMap << YAML::Block;
        }
        void Emit(YAML::Emitter& out, const std::vector<MusicEffect>& effects)
        {
            out << YAML::BeginSeq;
            for (const MusicEffect& effect : effects)
            {
                out << YAML::BeginMap << YAML::Key << std::string(AudioEffectTypeToString(effect.Type)) << YAML::Value;
                Emit(out, effect.Parameters, effect.Type);
                out << YAML::EndMap;
            }
            out << YAML::EndSeq;
        }
    }

    int32_t DrumKeyFromName(const std::string& name)
    {
        for (const auto& [drum, key] : kDrumNames)
            if (name == drum)
                return key;
        return -1;
    }

    bool ParseSong(const std::string& text, MusicSong& outSong, std::string& outError)
    {
        try
        {
            MusicSong song;
            Parse(text, song);
            outSong = std::move(song);
            return true;
        }
        catch (const std::exception& e)
        {
            outError = e.what();
            return false;
        }
    }

    bool LoadSong(const std::filesystem::path& path, MusicSong& outSong, std::string& outError)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            outError = "Cannot open " + path.string();
            return false;
        }
        std::stringstream text;
        text << file.rdbuf();
        if (!ParseSong(text.str(), outSong, outError))
        {
            outError = path.filename().string() + ": " + outError;
            return false;
        }
        if (outSong.Name.empty())
            outSong.Name = path.stem().string();
        return true;
    }

    std::string SongText(const MusicSong& song)
    {
        const MusicSong plain;
        YAML::Emitter out;
        out << YAML::BeginMap;
        out << YAML::Key << "Song" << YAML::Value << song.Name;
        out << YAML::Key << "Tempo" << YAML::Value << NumberText(song.Tempo);
        out << YAML::Key << "Meter" << YAML::Value << NumberText(song.BeatsPerBar);
        if (song.Swing != 0.0f)
            out << YAML::Key << "Swing" << YAML::Value << FloatText(song.Swing) << YAML::Key << "SwingGrid" << YAML::Value << NumberText(song.SwingGrid);
        if (song.HumanizeMs != 0.0f || song.HumanizeVelocity != 0.0f)
        {
            out << YAML::Key << "Humanize" << YAML::Value << YAML::Flow << YAML::BeginMap << YAML::Key << "Time" << YAML::Value << FloatText(song.HumanizeMs)
                << YAML::Key << "Velocity" << YAML::Value << FloatText(song.HumanizeVelocity) << YAML::Key << "Seed" << YAML::Value << song.HumanizeSeed
                << YAML::EndMap << YAML::Block;
        }
        if (song.Loop)
            out << YAML::Key << "Loop" << YAML::Value << true;
        if (song.LoopBeats > 0.0)
            out << YAML::Key << "Length" << YAML::Value << NumberText(song.LoopBeats);
        if (song.LoudnessLufs != plain.LoudnessLufs)
            out << YAML::Key << "Loudness" << YAML::Value << FloatText(song.LoudnessLufs);
        if (song.CeilingDb != plain.CeilingDb)
            out << YAML::Key << "Ceiling" << YAML::Value << FloatText(song.CeilingDb);
        if (!song.Reverb.empty())
        {
            out << YAML::Key << "Reverb" << YAML::Value;
            Emit(out, song.Reverb, AudioEffectType::Reverb);
        }
        if (!song.Delay.empty())
        {
            out << YAML::Key << "Delay" << YAML::Value;
            Emit(out, song.Delay, AudioEffectType::Delay);
        }
        if (!song.Master.empty())
        {
            out << YAML::Key << "Master" << YAML::Value;
            Emit(out, song.Master);
        }
        out << YAML::Key << "Tracks" << YAML::Value << YAML::BeginSeq;
        const MusicTrack standard;
        for (const MusicTrack& track : song.Tracks)
        {
            out << YAML::BeginMap;
            out << YAML::Key << "Name" << YAML::Value << track.Name << YAML::Key << "Instrument" << YAML::Value << track.Instrument;
            auto number = [&](const char* key, float value, float usual)
            {
                if (value != usual)
                    out << YAML::Key << key << YAML::Value << FloatText(value);
            };
            number("Volume", track.GainDb, standard.GainDb);
            number("Pan", track.Pan, standard.Pan);
            if (!track.Layer.empty())
                out << YAML::Key << "Layer" << YAML::Value << track.Layer;
            number("Reverb", track.ReverbSendDb, standard.ReverbSendDb);
            number("Delay", track.DelaySendDb, standard.DelaySendDb);
            if (track.Mute)
                out << YAML::Key << "Mute" << YAML::Value << true;
            if (track.Drums != (track.Instrument == "Chip Drums" || IsDrumKit(track.Instrument)))
                out << YAML::Key << "Drums" << YAML::Value << track.Drums;
            if (track.Voices != standard.Voices)
                out << YAML::Key << "Voices" << YAML::Value << track.Voices;
            if (track.Mode != standard.Mode)
                out << YAML::Key << "Mode" << YAML::Value << VoiceModeName(track.Mode);
            if (!track.DuckBy.empty())
            {
                out << YAML::Key << "Duck" << YAML::Value << YAML::Flow << YAML::BeginMap << YAML::Key << "By" << YAML::Value << track.DuckBy;
                for (const auto& [drum, key] : kDrumNames)
                    if (key == track.DuckKey)
                        out << YAML::Key << "Drum" << YAML::Value << drum;
                out << YAML::Key << "Amount" << YAML::Value << FloatText(track.DuckDb) << YAML::Key << "Beats" << YAML::Value << FloatText(track.DuckBeats)
                    << YAML::EndMap << YAML::Block;
            }
            if (!track.Fade.empty())
            {
                std::string fade;
                for (const MusicFadePoint& point : track.Fade)
                    fade += (fade.empty() ? "" : " ") + NumberText(point.Beat) + ":" + FloatText(point.Db);
                out << YAML::Key << "Fade" << YAML::Value << YAML::DoubleQuoted << fade;
            }
            if (!track.Effects.empty())
            {
                out << YAML::Key << "Effects" << YAML::Value;
                Emit(out, track.Effects);
            }
            std::string notes;
            for (const MusicNote& note : track.Notes)
                notes += (notes.empty() ? "" : "\n") + NumberText(note.Start) + " " + NumberText(note.Length) + " " + MusicKeyName(note.Key) + " " + FloatText(note.Velocity);
            out << YAML::Key << "Notes" << YAML::Value << YAML::Literal << notes;
            out << YAML::EndMap;
        }
        out << YAML::EndSeq << YAML::EndMap;
        return std::string(out.c_str()) + "\n";
    }

    bool SaveSong(const MusicSong& song, const std::filesystem::path& path, std::string& outError)
    {
        std::ofstream file(path, std::ios::binary);
        file << SongText(song);
        if (!file)
        {
            outError = "Cannot write " + path.string();
            return false;
        }
        return true;
    }
}
