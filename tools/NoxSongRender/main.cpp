// NoxSongRender: renders a song to a WAV file without an audio device, through NoxAudio's audio-graph instruments.
//
//   NoxSongRender --list                                   the test songs and the built-in instruments
//   NoxSongRender --demo "Korobeiniki" [out.wav]           one test song
//   NoxSongRender --demos [folder]                         every test song, one WAV each
//   NoxSongRender song.mid [out.wav] [--track 2=Flute] [--gain 2=-3] [--mute 3] [--rate 44100]
//                                                          a Standard MIDI file on the chip instruments
//
// Prints each track (instrument, notes), the length, the voices played and the peak level.

#include "NoxAudio/AudioGraph.h"
#include "NoxAudio/Music.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace NoxAudio;

namespace
{
    void PrintUsage()
    {
        std::printf("NoxSongRender - renders songs to WAV with NoxAudio's audio-graph instruments\n\n"
                    "  NoxSongRender --list\n"
                    "  NoxSongRender --demo \"Korobeiniki\" [out.wav]\n"
                    "  NoxSongRender --demos [folder]\n"
                    "  NoxSongRender song.mid [out.wav] [--track N=Instrument] [--gain N=dB] [--mute N] [--rate Hz]\n\n"
                    "Tracks are numbered from 1 as printed. Instruments: ");
        const std::vector<std::string> names = BuiltInInstrumentNames();
        for (size_t i = 0; i < names.size(); ++i)
            std::printf("%s%s", names[i].c_str(), i + 1 < names.size() ? ", " : "\n");
    }

    bool Render(const MusicSong& song, const std::filesystem::path& out, float rate)
    {
        std::printf("\n%s  (%.1f BPM)\n", song.Name.c_str(), song.Tempo);
        for (size_t i = 0; i < song.Tracks.size(); ++i)
        {
            const MusicTrack& track = song.Tracks[i];
            std::printf("  %2zu  %-28s %-14s %5zu notes  %+5.1f dB%s\n", i + 1, track.Name.c_str(), track.Instrument.c_str(), track.Notes.size(),
                        track.GainDb, track.Mute ? "  muted" : "");
        }
        MusicRenderSettings settings;
        settings.SampleRate = rate;
        MusicRenderResult result;
        std::string error;
        if (!RenderSong(song, settings, result, error))
        {
            std::printf("  error: %s\n", error.c_str());
            return false;
        }
        for (const std::string& warning : result.Warnings)
            std::printf("  warning: %s\n", warning.c_str());
        if (!WriteWav16(out, result.Interleaved, 2, static_cast<uint32_t>(rate), error))
        {
            std::printf("  error: %s\n", error.c_str());
            return false;
        }
        std::printf("  -> %s  %.2f s, %u voices, peak %.1f dBFS\n", out.string().c_str(), result.Frames / rate, result.Voices,
                    result.Peak > 0.0f ? 20.0f * std::log10(result.Peak) : -120.0f);
        return true;
    }

    // "2=Flute" -> 1, "Flute"
    bool SplitTrackArgument(const std::string& text, size_t trackCount, size_t& outIndex, std::string& outValue)
    {
        const size_t equals = text.find('=');
        const int number = std::atoi(text.substr(0, equals).c_str());
        if (number < 1 || static_cast<size_t>(number) > trackCount)
        {
            std::printf("error: \"%s\": there is no track %d (the file has %zu)\n", text.c_str(), number, trackCount);
            return false;
        }
        outIndex = static_cast<size_t>(number - 1);
        outValue = equals == std::string::npos ? std::string() : text.substr(equals + 1);
        return true;
    }
}

int main(int argc, char** argv)
{
    RegisterAudioGraphNodeTypes();
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || args[0] == "--help" || args[0] == "-h")
    {
        PrintUsage();
        return args.empty() ? 1 : 0;
    }
    float rate = 48000.0f;
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--rate")
            rate = static_cast<float>(std::atof(args[i + 1].c_str()));

    if (args[0] == "--list")
    {
        std::printf("Test songs:\n");
        for (const std::string& name : DemoSongNames())
            std::printf("  %s\n", name.c_str());
        std::printf("Instruments:\n");
        for (const std::string& name : BuiltInInstrumentNames())
            std::printf("  %s\n", name.c_str());
        return 0;
    }
    if (args[0] == "--demos")
    {
        const std::filesystem::path folder = args.size() > 1 && args[1] != "--rate" ? args[1] : ".";
        std::filesystem::create_directories(folder);
        bool ok = true;
        for (const std::string& name : DemoSongNames())
        {
            MusicSong song;
            MakeDemoSong(name, song);
            ok = Render(song, folder / (name + ".wav"), rate) && ok;
        }
        return ok ? 0 : 1;
    }
    if (args[0] == "--demo")
    {
        MusicSong song;
        if (args.size() < 2 || !MakeDemoSong(args[1], song))
        {
            std::printf("error: name a test song: --demo \"Korobeiniki\" (see --list)\n");
            return 1;
        }
        const std::filesystem::path out = args.size() > 2 && args[2] != "--rate" ? args[2] : args[1] + ".wav";
        return Render(song, out, rate) ? 0 : 1;
    }

    const std::filesystem::path input = args[0];
    MusicSong song;
    std::string error;
    if (!ImportMidi(input, song, error))
    {
        std::printf("error: %s\n", error.c_str());
        return 1;
    }
    std::filesystem::path out = input;
    out.replace_extension(".wav");
    for (size_t i = 1; i < args.size(); ++i)
    {
        const std::string& arg = args[i];
        size_t track = 0;
        std::string value;
        if ((arg == "--track" || arg == "--gain" || arg == "--mute") && i + 1 < args.size())
        {
            if (!SplitTrackArgument(args[++i], song.Tracks.size(), track, value))
                return 1;
            if (arg == "--track")
            {
                const std::vector<std::string> names = BuiltInInstrumentNames();
                if (std::find(names.begin(), names.end(), value) == names.end())
                {
                    std::printf("error: unknown instrument \"%s\" (see --list)\n", value.c_str());
                    return 1;
                }
                song.Tracks[track].Instrument = value;
                song.Tracks[track].Drums = false;
            }
            else if (arg == "--gain")
                song.Tracks[track].GainDb = static_cast<float>(std::atof(value.c_str()));
            else
                song.Tracks[track].Mute = true;
        }
        else if (arg == "--rate")
            ++i;
        else
            out = arg;
    }
    return Render(song, out, rate) ? 0 : 1;
}
