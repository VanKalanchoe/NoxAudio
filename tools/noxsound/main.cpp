// noxsound: NoxAudio's sounds and songs from the command line. A game keeps its audio as text (.nsfx sounds, .nsong songs); "noxsound
// build Assets/Audio" renders all of it to the .wav and .flac files the game plays, and says how each came out.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

#include "NoxAudio/AudioAnalysis.h"
#include "NoxAudio/AudioClip.h"
#include "NoxAudio/AudioFile.h"
#include "NoxAudio/AudioGraph.h"
#include "NoxAudio/SongFile.h"
#include "NoxAudio/SoundEffect.h"

using namespace NoxAudio;
namespace fs = std::filesystem;

namespace
{
    constexpr const char* kUsage =
        "noxsound build <file or folder>... [--out <folder>] [--rate 48000] [--only <name>]\n"
        "    Renders every .nsfx (each sound to <name>.wav) and .nsong (to <name>.flac, a layer to <name>.<layer>.flac), beside the\n"
        "    file or into --out. Files that come out the same are left alone. --only also shows the octave bands and a song's tracks one by one.\n"
        "noxsound check <file or folder>...\n"
        "    Measures sound files: length, loudness, peak, DC, loop seam and the octave bands. (loop seam: up to 1 it does not click)\n"
        "noxsound compare <folder> <folder>\n"
        "    How far apart the files of the same names sound: the difference, loudness and octave bands in dB.\n"
        "noxsound preset <name> [--seed 1] [--count 1] [--out <file.nsfx>]\n"
        "    New sounds of a kind, as text: change them by hand, or build them as they are.\n"
        "noxsound mutate <file.nsfx> [--sound <name>] [--amount 0.1] [--seed 1] [--count 4] [--out <file.nsfx>]\n"
        "    Variations of a sound.\n"
        "noxsound midi <file.mid> <file.nsong>\n"
        "    A MIDI file as a song to edit.\n"
        "noxsound list\n"
        "    The sound presets, the instruments, the effects with their parameters.\n";

    struct Arguments
    {
        std::vector<std::string> Files;
        std::string Out, Only, Sound;
        uint32_t Seed = 1, Count = 0, Rate = 48000;
        float Amount = 0.1f;
    };

    std::string Lower(std::string text)
    {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    bool Collect(const std::vector<std::string>& given, std::initializer_list<const char*> extensions, std::vector<fs::path>& out)
    {
        auto wanted = [&](const fs::path& path)
        { return std::any_of(extensions.begin(), extensions.end(), [&](const char* extension) { return Lower(path.extension().string()) == extension; }); };
        for (const std::string& name : given)
        {
            std::error_code error;
            if (fs::is_directory(name, error))
            {
                std::vector<fs::path> found;
                for (const fs::directory_entry& entry : fs::recursive_directory_iterator(name, error))
                    if (entry.is_regular_file() && wanted(entry.path()))
                        found.push_back(entry.path());
                std::sort(found.begin(), found.end());
                out.insert(out.end(), found.begin(), found.end());
            }
            else if (fs::exists(name, error) && wanted(name))
                out.emplace_back(name);
            else
            {
                std::fprintf(stderr, "error: %s is not a folder or a file this reads\n", name.c_str());
                return false;
            }
        }
        return true;
    }

    void PrintHeader()
    {
        std::printf("%-34s %8s %3s %7s %7s %7s %7s %6s %5s %6s\n", "", "seconds", "ch", "LUFS", "max LU", "peak", "true pk", "DC %", "seam", "limit");
    }
    void Print(const std::string& name, const std::vector<float>& samples, uint32_t channels, uint32_t rate, float limitedDb, bool bands)
    {
        const AudioMeasurement m = MeasureAudio(samples, channels, rate);
        std::printf("%-34s %8.3f %3u %7.1f %7.1f %7.2f %7.2f %6.2f %5.2f %6.1f\n", name.c_str(), m.Seconds, channels, m.LoudnessLufs, m.EffectLoudnessLufs, m.PeakDb,
                    m.TruePeakDb, m.Dc * 100.0f, m.LoopSeam, limitedDb);
        if (bands)
        {
            std::printf("    bands 31 .. 16k Hz:");
            for (float band : MeasureOctaveBands(samples, channels, rate))
                std::printf(" %4.0f", band);
            std::printf("\n");
        }
    }

    // Written only when it is another sound than the one there: a rebuild leaves the files (and the version control) alone.
    bool Write(const fs::path& path, const std::vector<float>& samples, uint32_t channels, uint32_t rate, int& written)
    {
        fs::path fresh = path;
        fresh.replace_extension(".new" + path.extension().string());
        std::string error;
        if (!WriteAudioFile(fresh, samples, channels, rate, error))
        {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return false;
        }
        auto bytes = [](const fs::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        std::error_code code;
        if (fs::exists(path, code) && bytes(path) == bytes(fresh))
        {
            fs::remove(fresh, code);
            return true;
        }
        fs::rename(fresh, path, code);
        if (code)
        {
            std::fprintf(stderr, "error: %s cannot be replaced (%s)\n", path.string().c_str(), code.message().c_str());
            fs::remove(fresh, code);
            return false;
        }
        ++written;
        return true;
    }

    int Build(const Arguments& arguments)
    {
        std::vector<fs::path> files;
        if (arguments.Files.empty() || !Collect(arguments.Files, { kSoundEffectExtension, kSongExtension }, files))
            return 1;
        RegisterAudioGraphNodeTypes();
        const auto started = std::chrono::steady_clock::now();
        int rendered = 0, written = 0, failed = 0;
        PrintHeader();
        for (const fs::path& file : files)
        {
            const fs::path folder = arguments.Out.empty() ? file.parent_path() : fs::path(arguments.Out);
            std::error_code code;
            if (!folder.empty())
                fs::create_directories(folder, code);
            std::string error;
            if (Lower(file.extension().string()) == kSoundEffectExtension)
            {
                std::vector<SoundEffect> effects;
                if (!LoadSoundEffects(file, effects, error))
                {
                    std::fprintf(stderr, "error: %s\n", error.c_str());
                    ++failed;
                    continue;
                }
                for (const SoundEffect& effect : effects)
                {
                    if (!arguments.Only.empty() && effect.Name != arguments.Only)
                        continue;
                    for (int32_t v = 0; v < effect.Variants; ++v)
                    {
                        const std::string name = effect.Variants > 1 ? effect.Name + std::to_string(v + 1) : effect.Name;
                        SoundEffectResult result;
                        if (!RenderSoundEffect(v == 0 ? effect : MutateSoundEffect(effect, 0.07f, static_cast<uint32_t>(v)), arguments.Rate, result, error))
                        {
                            std::fprintf(stderr, "error: %s: %s\n", name.c_str(), error.c_str());
                            ++failed;
                            continue;
                        }
                        Print(name, result.Interleaved, result.Channels, arguments.Rate, result.LimitedDb, !arguments.Only.empty());
                        ++rendered;
                        failed += !Write(folder / (name + ".wav"), result.Interleaved, result.Channels, arguments.Rate, written);
                    }
                }
                continue;
            }
            if (!arguments.Only.empty() && file.stem().string() != arguments.Only)
                continue;
            MusicSong song;
            MusicRenderSettings settings;
            settings.SampleRate = static_cast<float>(arguments.Rate);
            settings.MaxTailSeconds = kSongTailSeconds;
            MusicRenderResult result;
            if (!LoadSong(file, song, error) || !RenderSong(song, settings, result, error))
            {
                std::fprintf(stderr, "error: %s\n", error.c_str());
                ++failed;
                continue;
            }
            const std::string name = file.stem().string();
            Print(name, result.Interleaved, 2, arguments.Rate, result.LimitedDb, !arguments.Only.empty());
            if (!arguments.Only.empty()) // how loud each track is by itself, before the song's loudness: what to balance the mix by
                for (size_t t = 0; t < song.Tracks.size(); ++t)
                {
                    MusicRenderSettings alone = settings;
                    MusicRenderResult track;
                    alone.OnlyTrack = static_cast<int32_t>(t);
                    if (RenderSong(song, alone, track, error))
                        Print("  - " + song.Tracks[t].Name, track.Interleaved, 2, arguments.Rate, 0.0f, true);
                }
            for (const std::string& warning : result.Warnings)
                std::printf("    %s\n", warning.c_str());
            ++rendered;
            if (result.Stems.empty())
                failed += !Write(folder / (name + ".flac"), result.Interleaved, 2, arguments.Rate, written);
            for (const MusicRenderResult::Stem& stem : result.Stems)
            {
                const std::string stemName = stem.Name.empty() ? name : name + "." + stem.Name;
                Print("  " + stemName, stem.Interleaved, 2, arguments.Rate, 0.0f, false);
                failed += !Write(folder / (stemName + ".flac"), stem.Interleaved, 2, arguments.Rate, written);
            }
        }
        std::printf("%d rendered, %d files written, %d failed, %.1f s\n", rendered, written, failed,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        return failed ? 1 : 0;
    }

    // Two folders with files of the same names: how far apart they sound (after a change of the library or of an instrument).
    int Compare(const Arguments& arguments)
    {
        if (arguments.Files.size() != 2)
        {
            std::fprintf(stderr, "error: compare needs two folders (or files)\n");
            return 2;
        }
        std::vector<fs::path> files;
        if (!Collect({ arguments.Files[0] }, { ".wav", ".flac", ".ogg", ".mp3" }, files))
            return 1;
        std::printf("%-28s %12s %10s %14s\n", "file", "difference", "loudness", "octave bands");
        std::printf("%-28s %12s %10s %14s\n", "", "dB", "dB", "within dB");
        for (const fs::path& file : files)
        {
            const fs::path other = fs::is_directory(arguments.Files[1]) ? fs::path(arguments.Files[1]) / file.filename() : fs::path(arguments.Files[1]);
            const auto a = AudioClip::Load(file, AudioLoadType::DecompressOnLoad), b = AudioClip::Load(other, AudioLoadType::DecompressOnLoad);
            if (!a || !b || a->GetChannels() != b->GetChannels() || a->GetSampleRate() != b->GetSampleRate())
            {
                std::printf("%-28s %12s\n", file.stem().string().c_str(), "missing");
                continue;
            }
            const std::vector<float>& x = a->GetSamples();
            const std::vector<float>& y = b->GetSamples();
            double difference = 0.0, whole = 1e-20;
            for (size_t i = 0; i < std::max(x.size(), y.size()); ++i)
            {
                const double p = i < x.size() ? x[i] : 0.0, q = i < y.size() ? y[i] : 0.0;
                difference += (p - q) * (p - q);
                whole += p * p;
            }
            const uint32_t channels = a->GetChannels(), rate = a->GetSampleRate();
            const std::vector<float> bandsA = MeasureOctaveBands(x, channels, rate), bandsB = MeasureOctaveBands(y, channels, rate);
            const float loudest = *std::max_element(bandsA.begin(), bandsA.end());
            float bands = 0.0f;
            for (size_t i = 0; i < bandsA.size(); ++i)
                if (bandsA[i] > loudest - 40.0f)
                    bands = std::max(bands, std::fabs(bandsA[i] - bandsB[i]));
            const float loudness = MeasureAudio(y, channels, rate).EffectLoudnessLufs - MeasureAudio(x, channels, rate).EffectLoudnessLufs;
            if (difference == 0.0)
                std::printf("%-28s %12s\n", file.stem().string().c_str(), "same");
            else
                std::printf("%-28s %12.1f %10.2f %14.2f\n", file.stem().string().c_str(), 10.0 * std::log10(difference / whole), loudness, bands);
        }
        return 0;
    }

    int Check(const Arguments& arguments)
    {
        std::vector<fs::path> files;
        if (arguments.Files.empty() || !Collect(arguments.Files, { ".wav", ".flac", ".ogg", ".mp3" }, files))
            return 1;
        int failed = 0;
        PrintHeader();
        for (const fs::path& file : files)
        {
            const Ref<AudioClip> clip = AudioClip::Load(file, AudioLoadType::DecompressOnLoad);
            if (!clip)
            {
                std::fprintf(stderr, "error: %s cannot be read\n", file.string().c_str());
                ++failed;
                continue;
            }
            Print(file.filename().string(), clip->GetSamples(), clip->GetChannels(), clip->GetSampleRate(), 0.0f, true);
        }
        return failed ? 1 : 0;
    }

    int WriteText(const std::string& text, const std::string& out)
    {
        if (out.empty())
        {
            std::fputs(text.c_str(), stdout);
            return 0;
        }
        std::ofstream file(out, std::ios::binary);
        file << text;
        if (!file)
        {
            std::fprintf(stderr, "error: cannot write %s\n", out.c_str());
            return 1;
        }
        return 0;
    }

    int Preset(const Arguments& arguments)
    {
        std::vector<SoundEffect> effects;
        for (uint32_t i = 0; i < std::max(arguments.Count, 1u); ++i)
        {
            SoundEffect effect;
            if (arguments.Files.size() != 1 || !MakeSoundEffect(arguments.Files[0], arguments.Seed + i, effect))
            {
                std::fprintf(stderr, "error: name one preset (noxsound list)\n");
                return 1;
            }
            if (arguments.Count > 1)
                effect.Name += std::to_string(i + 1);
            effects.push_back(std::move(effect));
        }
        return WriteText(SoundEffectText(effects), arguments.Out);
    }

    int Mutate(const Arguments& arguments)
    {
        std::vector<SoundEffect> effects, out;
        std::string error;
        if (arguments.Files.size() != 1 || !LoadSoundEffects(arguments.Files[0], effects, error))
        {
            std::fprintf(stderr, "error: %s\n", error.empty() ? "name one .nsfx file" : error.c_str());
            return 1;
        }
        for (const SoundEffect& effect : effects)
        {
            if (!arguments.Sound.empty() && effect.Name != arguments.Sound)
                continue;
            for (uint32_t i = 0; i < (arguments.Count ? arguments.Count : 4u); ++i)
            {
                out.push_back(MutateSoundEffect(effect, arguments.Amount, arguments.Seed + i));
                out.back().Name = effect.Name + std::to_string(i + 1);
            }
        }
        if (out.empty())
        {
            std::fprintf(stderr, "error: there is no sound '%s'\n", arguments.Sound.c_str());
            return 1;
        }
        return WriteText(SoundEffectText(out), arguments.Out);
    }

    int List()
    {
        std::printf("Sound presets:\n ");
        for (const std::string& name : SoundEffectPresetNames())
            std::printf(" %s", name.c_str());
        std::printf("\n\nInstruments:\n");
        for (const std::string& name : BuiltInInstrumentNames())
            std::printf("  %s\n", name.c_str());
        std::printf("\nEffects:\n");
        for (int type = 0; type < static_cast<int>(AudioEffectType::Count); ++type)
        {
            const AudioEffectInfo& info = GetAudioEffectInfo(static_cast<AudioEffectType>(type));
            if (info.Type == AudioEffectType::ConvolutionReverb || info.Type == AudioEffectType::AcousticReverb)
                continue;
            std::printf("  %s: %s\n", info.Name.c_str(), info.Description.c_str());
            for (const AudioEffectParameterInfo& parameter : info.Parameters)
            {
                std::printf("      %s  %g .. %g %s (%g)", parameter.Name.c_str(), parameter.Min, parameter.Max, parameter.Unit.c_str(), parameter.Default);
                for (const std::string& option : parameter.Options)
                    std::printf(" %s", option.c_str());
                std::printf("\n");
            }
        }
        return 0;
    }
}

int main(int argc, char** argv)
{
    const std::string command = argc > 1 ? argv[1] : "";
    Arguments arguments;
    for (int i = 2; i < argc; ++i)
    {
        const std::string word = argv[i];
        if (word.rfind("--", 0) != 0)
        {
            arguments.Files.push_back(word);
            continue;
        }
        const char* value = i + 1 < argc ? argv[++i] : nullptr;
        if (!value)
        {
            std::fprintf(stderr, "error: %s needs a value\n", word.c_str());
            return 1;
        }
        if (word == "--out") arguments.Out = value;
        else if (word == "--only") arguments.Only = value;
        else if (word == "--sound") arguments.Sound = value;
        else if (word == "--seed") arguments.Seed = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
        else if (word == "--count") arguments.Count = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
        else if (word == "--rate") arguments.Rate = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
        else if (word == "--amount") arguments.Amount = std::strtof(value, nullptr);
        else
        {
            std::fprintf(stderr, "error: there is no option %s\n\n%s", word.c_str(), kUsage);
            return 1;
        }
    }
    if (command == "build") return Build(arguments);
    if (command == "check") return Check(arguments);
    if (command == "compare") return Compare(arguments);
    if (command == "preset") return Preset(arguments);
    if (command == "mutate") return Mutate(arguments);
    if (command == "list") return List();
    if (command == "midi" && arguments.Files.size() == 2)
    {
        MusicSong song;
        std::string error;
        if (ImportMidi(arguments.Files[0], song, error) && SaveSong(song, arguments.Files[1], error))
            return 0;
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    std::fputs(kUsage, command.empty() || command == "--help" ? stdout : stderr);
    return command.empty() || command == "--help" ? 0 : 1;
}
