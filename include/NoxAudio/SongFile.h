#pragma once

// Songs as text (.nsong, YAML): written by hand, or saved from a MusicSong. RenderSong (Music.h) plays what comes out.
//
//   Song: Meadow
//   Tempo: 96
//   Meter: 4                       # beats in a bar
//   Swing: 0.4                     # 0 straight .. 1 triplets; SwingGrid: 0.5 (eighths) or 0.25 (sixteenths)
//   Humanize: { Time: 8, Velocity: 0.1, Seed: 1 }     # at most ms early or late, at most this much louder or softer
//   Loop: true                     # the end runs into the start without a seam
//   Loudness: -18                  # LUFS; Ceiling: -1 (dBFS); Volume: 1.5 (dB, the master fader; moves the Loudness)
//                                  # SoftLimit: true bends peaks instead (not together with Loudness or layers)
//   Reverb: { Decay Time: 2.2 }    # what the tracks' Reverb send goes to, by the Reverb effect's own parameter names
//   Delay: { Beats: 0.75, Feedback: 0.35 }            # the same for Delay; Beats sets both sides' time
//   Chords: { verse: "Am:4 F C G/B" }
//   Patterns:
//     tune: "A4:1 C5:.5 D | E:2 - | [C5 E]:2 G4 ~ |"
//     arpeggio: { Chords: verse, Steps: "1 2 3 1' 3 2", Length: 0.5, Low: C4 }
//     beat: { Grid: 0.25, kick: "x... x...", hat: "x.x. x.x.", snare: ".... X..." }
//   Tracks:
//     - { Name: Lead, Instrument: Soft Lead, Volume: -4, Pan: 0.1, Reverb: -12, Play: "tune*2 rest:8 tune+12" }
//     - { Name: Drums, Instrument: Studio Kit, Play: beat*, Layer: combat }
//
// Notes: a letter with # or b and an octave (kept from the note before when left out); ":length" in beats (kept too), "!0.6" a
// velocity for this one, "-" a rest, "~" holds the note before on, "[C4 E G]" a chord. "|" is checked: it must fall on a bar line.
// Chord steps: 1, 2, 3 ... the chord's tones upwards from Low, "R" its bass, "F" its fifth under or over that, "*" all of it; ' and ,
// an octave up and down. The steps go round until the chords end. Chords: a letter, then nothing (major), m, 7, maj7, m7, 6, m6, 9,
// m9, maj9, add9, madd9, sus2, sus4, 7sus4, dim, dim7, m7b5, aug or 5, and /bass.
// Drums: x a hit, X an accent, o a soft one, g a ghost, "." nothing; by name (kick, snare, rim, clap, hat, openhat, lowtom, midtom,
// hightom, crash, ride, shaker, tambourine, cowbell, lowconga, highconga, woodblock, triangle).
// Play: patterns in order; "*4" four times, "*" until the song ends, "+12" semitones up, "!0.7" velocity times 0.7, "rest:8" beats.
// Tracks also take Transpose, Gate (a note's sounding part, 0.95), Velocity, Voices, Mode, Mute, Duck { By, Drum, Amount, Beats },
// Fade "0:-20 16:0" (beat:dB), Effects [ { Chorus: { Rate: 0.6 } } ], Notes (Note Clip text) in place of Play, Dials { Attack: 0.2 }
// (the instrument's, InstrumentLibrary.h), Sample (the Sampler's file, from the song's folder). An effect with "Bypass: true" is kept
// but not heard. Duck's Drum is a name or a key number. "Studio: { ... }" is Nox Studio's: what it remembers about the song.

#include <filesystem>
#include <string>

#include "NoxAudio/Music.h"

namespace NoxAudio
{
    inline constexpr const char* kSongExtension = ".nsong";

    // False with what is wrong and where ("Tracks > Lead > Play: no pattern 'tune2'") in outError. A setting, effect or dial it does
    // not know is a mistake too; with `keepUnknown` it is kept in the song (its Unknown) and written back by SongText: for an editor,
    // which must not lose what a newer version wrote.
    bool ParseSong(const std::string& text, MusicSong& outSong, std::string& outError, bool keepUnknown = false);
    bool LoadSong(const std::filesystem::path& path, MusicSong& outSong, std::string& outError, bool keepUnknown = false);
    // The song with every track's notes written out (Notes); ParseSong gives the same song back.
    std::string SongText(const MusicSong& song);
    // The song as a change of the text it was read from: comments, Chords, Patterns and everything that still says the same stay as
    // they were written; a changed track is written again, with its Play line as long as its notes are the ones that line gives.
    // `outWrittenOut`: the tracks whose Play line had to become Notes.
    std::string SongText(const MusicSong& song, const std::string& original, std::vector<std::string>* outWrittenOut = nullptr);
    bool SaveSong(const MusicSong& song, const std::filesystem::path& path, std::string& outError);

    // A rendered song as the files a game plays: <folder>/<name><extension> (".flac" or ".wav"), or for a song with layers that for
    // its base and <name>.<layer><extension> for each of the others. `outFiles`: all of them; `outChanged`: how many are new or different.
    bool WriteSongFiles(const MusicRenderResult& rendered, const std::filesystem::path& folder, const std::string& name, const std::string& extension,
                        uint32_t sampleRate, std::vector<std::filesystem::path>& outFiles, int& outChanged, std::string& outError);

    // "kick", "hat" ... -> the General MIDI drum key; -1: no such drum.
    int32_t DrumKeyFromName(const std::string& name);
}
