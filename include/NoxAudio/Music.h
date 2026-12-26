#pragma once

// Notes over time played by audio-graph instruments: the song model the music studio (Nox Studio) and the engine share.
//
// An instrument is an audio graph (.naudiograph) with four graph parameters that a song drives once per note:
//   Frequency (Float, Hz), Velocity (Float, 0..1), Note On (Trigger), Note Off (Trigger).
// Each note plays on its own instance of the instrument's graph (a voice), started at the note's sample and given Note Off
// at its end, then left to ring out; voices are summed per track, the track's gain (dB) and pan applied, tracks summed.
// A track plays at most Voices notes at once (its Mode: Poly / Mono / Legato, Voices.h); a note over the limit takes a voice
// over as the Instrument node does (ChooseVoiceToSteal), the old note fading out over kStealFadeSeconds.
// RenderSong does this offline (no audio device), so a song renders the same on every machine.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "NoxAudio/AudioDSP.h"
#include "NoxAudio/AudioEffects.h"
#include "NoxAudio/NodeGraph.h"
#include "NoxAudio/Voices.h"

namespace NoxAudio
{
    // The graph parameters an instrument reads.
    inline constexpr const char* kInstrumentFrequency = "Frequency";
    inline constexpr const char* kInstrumentVelocity = "Velocity";
    inline constexpr const char* kInstrumentNoteOn = "Note On";
    inline constexpr const char* kInstrumentNoteOff = "Note Off";

    struct MusicNote
    {
        double Start = 0.0;   // beats (quarter notes) from the song's start
        double Length = 1.0;  // beats
        int32_t Key = 60;     // MIDI key: 60 = C4 (261.63 Hz), 69 = A4 (440 Hz)
        float Velocity = 0.8f; // 0..1

        bool operator==(const MusicNote&) const = default;
    };

    // One of the mixer's effects in a song, with the parameters that are not at their defaults (by their names in GetAudioEffectInfo).
    struct MusicEffect
    {
        AudioEffectType Type = AudioEffectType::EQ;
        std::vector<std::pair<std::string, float>> Parameters;
        bool Bypass = false;   // kept, but not heard
        std::string Unknown;   // Type is Count: an effect this version does not know, as its text in the song file (kept, not heard)
        bool Cut = false;      // the line from its Out is deleted: the track is not heard (MusicTrack::Heard)

        bool operator==(const MusicEffect&) const = default;
    };
    struct MusicFadePoint
    {
        double Beat = 0.0;
        float Db = 0.0f;

        bool operator==(const MusicFadePoint&) const = default;
    };

    enum class ModSourceType : uint8_t { LFO, Heart, Envelope, Random };
    enum class ModTargetType : uint8_t { Volume, Pan, EffectParam, Pitch };

    struct MusicModulator
    {
        ModSourceType Source = ModSourceType::LFO;
        ModTargetType Target = ModTargetType::Volume;
        int Shape = 0;            // LFO: 0=Sine, 1=Tri, 2=Saw, 3=Square; Heart: 0=Pump, 1=Pulse
        float RateBeats = 1.0f;   // BPM-synced cycle length in beats (e.g. 1.0 = 1/4 note, 0.5 = 1/8, 4.0 = 1 bar)
        float Depth = 0.5f;       // -1.0..+1.0 modulation intensity
        int EffectIndex = -1;     // Target effect index on this track when Target == EffectParam
        std::string Parameter;    // Target effect parameter name (e.g. "Frequency", "Mix", "Warmth")
        std::string SidechainTrack; // Optional track name driving Heart/Sidechain pump
        bool Bypass = false;

        bool operator==(const MusicModulator&) const = default;
    };

    struct MusicTrack
    {
        std::string Name;
        std::string Instrument; // a built-in instrument's name (BuiltInInstrumentNames) or a name the resolver knows
        float GainDb = 0.0f;    // at or below AudioDSP::kSilenceDb (-80 dB) silent, as the Mixer node's Volume
        float Pan = 0.0f;       // -1 left .. +1 right (equal power)
        bool Mute = false;
        bool Drums = false;     // notes pick a drum by key (General MIDI drum keys: 36 kick, 38 snare, 42 closed hat ...)
        int32_t Voices = kDefaultVoices;  // notes sounding at once, 1..kMaxVoices (Poly); ringing release tails count
        VoiceMode Mode = VoiceMode::Poly; // Mono / Legato: one voice (Voices is not used)
        std::vector<MusicNote> Notes;
        std::vector<std::pair<std::string, float>> Dials; // the instrument's dials that are not at their defaults (InstrumentLibrary.h)
        std::string Sample;     // the Sampler's audio file, relative to MusicSong::Folder (or absolute), as UTF-8

        // The mix. A song that uses none of it renders as before it existed, bit for bit.
        std::vector<MusicEffect> Effects;           // before the track's gain, in order
        float ReverbSendDb = AudioDSP::kSilenceDb;  // how much of the track (after its gain) goes to the song's Reverb ...
        float DelaySendDb = AudioDSP::kSilenceDb;   // ... and to its Delay
        std::string DuckBy;                         // another track's name: every note of it (or only of DuckKey) turns this one down ...
        int32_t DuckKey = -1;
        float DuckDb = 6.0f;                        // ... by this much, and it comes back over DuckBeats: the pump of a side chain
        float DuckBeats = 0.5f;
        std::vector<MusicFadePoint> Fade;           // the gain over the song, on top of GainDb: straight lines between the points
        std::vector<MusicModulator> Modulations;    // BPM-synced LFO / Heart / Envelope / Random modulation routes
        float GlideSeconds = 0.0f;                  // universal portamento slide time between notes (0 = off)
        std::string Layer;                          // the stem it is part of ("": the base), MusicRenderResult::Stems
        std::vector<std::pair<std::string, std::string>> Unknown; // settings of its song file this version does not know: key, YAML

        // Deleted lines of the song's graph: On Play -> Note Clip, Note Clip -> instrument, instrument -> the first effect or the mixer
        // (each effect has its own, MusicEffect::Cut). A track with any of them deleted is silent, as with Mute, until it is connected again.
        bool PlayCut = false, NotesCut = false, OutCut = false;
        bool Heard() const
        {
            bool heard = !Mute && !PlayCut && !NotesCut && !OutCut;
            for (const MusicEffect& effect : Effects)
                heard = heard && !effect.Cut;
            return heard;
        }

        bool operator==(const MusicTrack&) const = default;
    };

    struct MusicSong
    {
        std::string Name;
        double Tempo = 120.0; // beats per minute
        std::vector<MusicTrack> Tracks;

        double BeatsPerBar = 4.0;
        float Swing = 0.0f;           // 0 straight .. 1 triplets: how late every second SwingGrid (0.5: eighths) comes
        double SwingGrid = 0.5;
        float HumanizeMs = 0.0f;      // each note up to this early or late, up to HumanizeVelocity (0.1: 10 %) louder or softer,
        float HumanizeVelocity = 0.0f; // the same way every time (HumanizeSeed)
        uint32_t HumanizeSeed = 1;
        bool Loop = false;            // rendered to be repeated: exactly LoopBeats long, what rings on at the end wrapped into the start
        double LoopBeats = 0.0;       // 0: the notes' end, up to a whole bar
        std::vector<std::pair<std::string, float>> Reverb; // parameters of the effect the ReverbSends go to (its Wet and Dry are not used)
        std::vector<std::pair<std::string, float>> Delay;  // the same; "Beats" sets the time of both sides in beats
        std::vector<MusicEffect> Master;
        float LoudnessLufs = 0.0f;    // below 0: the finished song is brought to this loudness (BS.1770) ...
        float CeilingDb = -1.0f;      // ... with no sample over this (a limiter; a song with layers is only turned down: its stems still add up)
        float VolumeDb = 0.0f;        // the master fader; with a LoudnessLufs it moves that
        bool LeftCut = false, RightCut = false; // the lines from the mixer to the output's left / right are deleted: that side is silent
        bool SoftLimit = false;       // peaks over -1.4 dBFS bent instead of clipped (not with LoudnessLufs or layers, which have the Ceiling)

        std::filesystem::path Folder; // where relative Samples are (LoadSong: the song file's folder); not part of the song's text
        std::vector<std::pair<std::string, std::string>> Studio;  // Nox Studio's own notes in the file (the export's format ...)
        std::vector<std::pair<std::string, std::string>> Unknown; // settings of the file this version does not know: key, YAML

        bool operator==(const MusicSong&) const = default;

        double LengthBeats() const;
        double BeatsToSeconds(double beats) const { return beats * 60.0 / Tempo; }
    };

    // Built-in instruments, as audio graphs that follow the instrument parameters above. One voice node each (SynthNodes.cpp):
    //   Struck Voice: Piano, Felt Piano, Marimba, Vibraphone, Glockenspiel, Music Box, Kalimba, Tubular Bells, Steel Drum;
    //   Plucked String: Nylon Guitar, Steel Guitar, Harp, Pizzicato, Banjo, Electric Bass;
    //   Synth Voice: Synth Bass, Square Bass, Sub Bass, Synth Lead, Soft Lead, Synth Pluck, Square Pluck, Strings, Warm Pad, Dark Pad,
    //   Synth Brass; FM Voice: Electric Piano, Organ, FM Bass, FM Bell; Drum Voice: Studio Kit, Electronic Kit, Hand Drums.
    // Built of smaller nodes:
    //   "Flute" (STK's physical model, the Flute node), "Square Lead", "Pulse 25", "Triangle Bass" (Oscillator -> ADSR Envelope),
    //   "Soft Pad" (detuned saws -> Ladder Filter opening with the envelope -> Chorus -> Reverb), "Glass Bell" (four sine partials
    //   at a free bar's modes -> Reverb),
    //   and the chip drums "Chip Kick", "Chip Snare", "Chip Hat", "Chip Tom" (Oscillator / Noise -> AD Envelope).
    std::vector<std::string> BuiltInInstrumentNames();
    bool MakeBuiltInInstrument(const std::string& name, NodeGraph& outGraph);

    // The built-in drum played for a General MIDI drum key (35 - 81); empty for keys it has no drum for.
    std::string ChipDrumForKey(int32_t key);
    // "Studio Kit", "Electronic Kit", "Hand Drums": an instrument that plays a drum per key itself (a Drum Voice node by key). On a
    // Drums track any other Instrument means the chip drums.
    bool IsDrumKit(const std::string& instrument);

    // A Note Clip node's Note List: notes as text, "<start beat> <length in beats> <key> [velocity]" separated by ';' or new
    // lines; the key is a MIDI number (60) or a name (C4, F#3, Bb2: C4 = 60, sharps # and flats b), velocity 0..1 (0.8 when left
    // out). "0 1 C4; 0 1 E4; 0 1 G4" is a C major chord on the first beat. False with the first mistake in outError (the notes
    // before it are kept); the notes come out sorted by start.
    bool ParseNoteClipText(const std::string& text, std::vector<MusicNote>& outNotes, std::string& outError);
    std::string NoteClipText(const std::vector<MusicNote>& notes);
    // How long a Note Clip plays before it loops or finishes when its Length is 0: its notes' end rounded up to a whole 4/4 bar.
    double NoteClipLoopBeats(const std::vector<MusicNote>& notes);
    // "C4" for 60 (sharps: "C#4").
    std::string MusicKeyName(int32_t key);

    // How long a voice may ring after its Note Off in a finished song (Nox Studio and noxsound: the same, so their songs are).
    inline constexpr float kSongTailSeconds = 18.0f;

    struct MusicRenderSettings
    {
        float SampleRate = 48000.0f;
        float MaxTailSeconds = 4.0f; // a voice is stopped this long after its Note Off at the latest
        // Looks up instruments that are not built in (e.g. a .naudiograph file the studio loaded); may be empty.
        std::function<bool(const std::string& name, NodeGraph& outGraph)> ResolveInstrument;
        // Render one track only (its index; -1: every track). Its voices get the same random seeds as in the whole song, so the
        // tracks rendered one by one add up to the whole song exactly (a studio's stems).
        int32_t OnlyTrack = -1;
        // Ignore the tracks' Gain, Pan and Mute (unity gain, centre): for stems that a mixer gains and pans afterwards. The mix (sends,
        // effects, ducking, loudness, loop) is left out too: it is that mixer's.
        bool UnityTrackMix = false;
        // With OnlyTrack and UnityTrackMix: nothing trimmed off the end, for RenderTrackEffects.
        bool VoicesOnly = false;
        // Only what sounds from FromFrame to ToFrame (0: to the end), for hearing a change at the playhead at once: notes that ended more
        // than MaxTailSeconds before it are left out. With OnlyTrack, UnityTrackMix and VoicesOnly; the result begins at its FirstFrame.
        uint64_t FromFrame = 0, ToFrame = 0;
        // A track's notes are rendered on this many threads (0: as many as the processor has). The sound is the same with any number.
        uint32_t Threads = 0;
        // Set to true by another thread: RenderSong stops soon and returns false.
        const std::atomic<bool>* Cancel = nullptr;
    };

    struct MusicRenderResult
    {
        uint64_t FirstFrame = 0; // where in the song it begins (MusicRenderSettings::FromFrame)
        std::vector<float> Interleaved; // stereo, Left Right Left Right ...
        uint32_t Frames = 0;
        uint32_t Voices = 0;        // voices played (one per note; Legato: one per phrase)
        uint32_t StolenVoices = 0;  // voices that gave way to a note over a track's Voices (faded out early)
        float Peak = 0.0f; // the loudest sample before clipping (1.0 = full scale)
        std::vector<std::string> Warnings;
        // A song with layers: each of them alone, as long as the whole song; together they are Interleaved (to float rounding).
        struct Stem
        {
            std::string Name; // MusicTrack::Layer
            std::vector<float> Interleaved;
        };
        std::vector<Stem> Stems;
        float LoudnessLufs = 0.0f;  // of the finished song (0 when nothing was measured: no LoudnessLufs in the song)
        float LimitedDb = 0.0f;     // the most the limiter took off
        float GainDb = 0.0f;        // what the song was turned up by for its Loudness and Volume
    };

    bool RenderSong(const MusicSong& song, const MusicRenderSettings& settings, MusicRenderResult& outResult, std::string& outError);

    // RenderSong in steps, for a program that keeps the tracks and mixes them again (Nox Studio); together they give what RenderSong
    // gives. All of them take the song as PerformSong returns it, except RenderSong itself, which performs it.
    //   1. RenderSong with OnlyTrack, UnityTrackMix and VoicesOnly: one track's voices
    //   2. RenderTrackEffects: what rings on past a loop's end over its start, and the track's Effects
    //   3. MixTracks: faders, fades, ducking, sends, layers, Master, Loudness
    MusicSong PerformSong(const MusicSong& song); // swing and humanise put into the notes
    // How long a looping song is in frames; for others `longest` (its longest track) and room for its reverbs to die away.
    size_t SongFrames(const MusicSong& song, float sampleRate, size_t longest = 0);
    bool RenderTrackEffects(const MusicSong& song, size_t track, float sampleRate, size_t frames, std::vector<float>& audio, std::vector<std::string>& outWarnings,
                            std::string& outError);
    struct MusicMixSettings
    {
        float SampleRate = 48000.0f;
        size_t Frames = 0;                // SongFrames
        bool Finish = true;               // Volume, Loudness and SoftLimit
        std::optional<float> LoudnessGainDb; // use this gain and do not measure (a few tracks as loud as in the whole song)
    };
    // `trackAudio` gives a track's sound after step 2 (it may be shorter than the song); nullptr: the track is not heard.
    using MusicTrackSource = std::function<const std::vector<float>*(size_t track)>;
    bool MixTracks(const MusicSong& song, const MusicTrackSource& trackAudio, const MusicMixSettings& settings, MusicRenderResult& outResult, std::string& outError);
    // The track's Fade and ducking as a gain per frame; empty when it has none.
    std::vector<float> TrackEnvelope(const MusicSong& song, const MusicTrack& track, size_t frames, float sampleRate);
    // MusicSong::SoftLimit on one sample.
    float SoftLimitSample(float sample);

    // Standard MIDI file (.mid) -> song: one track per MIDI channel that plays notes, channel 10 as drums. Times keep their
    // real position (tempo changes included): the song's tempo is the file's first tempo and every note is placed in beats of it.
    // Instruments are picked from the channel's General MIDI program (chromatic percussion -> Glass Bell, basses -> Triangle
    // Bass, flutes / pipes -> Flute, Lead 1 square -> Square Lead, Lead 2 saw -> Pulse 25, synth pads -> Soft Pad, others ->
    // Square Lead / Pulse 25 in turn), and can be changed on the returned tracks.
    bool ImportMidi(const std::filesystem::path& path, MusicSong& outSong, std::string& outError);

    // Song -> Standard MIDI file (format 0, 480 ticks a beat): one channel per track (drums on channel 10), the tempo, a
    // General MIDI program per instrument (1-based: Flute 74, Triangle Bass 34, Pulse 25 82, Soft Pad 90, Glass Bell 10, the others Lead 1 81), velocities 1 - 127.
    bool ExportMidi(const MusicSong& song, const std::filesystem::path& path, std::string& outError);

    // 16-bit PCM WAV, interleaved samples clipped to -1..1.
    bool WriteWav16(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate,
                    std::string& outError);

    // Test songs written into the library: "Korobeiniki" (Russian folk song, 1861, public domain: lead, bass, drums),
    // "Ode to Joy" (Beethoven, 1824, public domain: flute and bass), "Nox Chip Groove" (written for NoxAudio: four chip parts),
    // "Nox Boot" (a start-up sound written for NoxAudio: Soft Pad and Glass Bell).
    std::vector<std::string> DemoSongNames();
    bool MakeDemoSong(const std::string& name, MusicSong& outSong);
}
