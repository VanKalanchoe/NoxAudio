# NoxAudio

Standalone C++20 3D spatial audio, DSP effects, MetaSounds-style audio node-graph, and acoustic baking engine extracted from the Nox engine.

## Features

- **Lock-Free Audio Engine (`AudioEngine`)**: Dedicated mixer & streaming threads, voice concurrency & virtualization, Doppler shift, and miniaudio device I/O (WAV, FLAC, MP3, Ogg Vorbis).
- **Bus Mixer & Snapshots (`AudioMixer`)**: Hierarchical buses, pre/post-fader sends, sidechain ducking, YAML serialization (`.nmixer`), and smooth snapshot blending.
- **14 DSP Effects (`AudioEffects`, `AudioDSP`)**: 4-band EQ, Filter, Compressor, Look-ahead Limiter, Gate, Stereo Delay, FDN Reverb, Partitioned FFT Convolution Reverb, Chorus, Flanger, Phaser, 2x-Oversampled Distortion, Bitcrusher, and Steam Audio Acoustic Reverb.
- **Audio Node Graph (`AudioGraph`)**: Composable MetaSounds-style DSP graphs with topological compilation, sub-graph inlining, live parameter/trigger modulation, and built-in synthesis/sampling/DSP nodes.
- **3D Spatial Audio & Acoustic Baking (`SpatialAudio`, `AcousticBake`, `AcousticData`)**: Powered by Steam Audio (HRTF binaural rendering, volumetric occlusion & transmission, real-time reflections, baked probe volumes, and dynamic pathing) with raw `AcousticMesh` geometry input and zero engine coupling.
- **Music (`Music.h`)**: Built-in instruments made of audio graphs (an STK-based physical-model **Flute** node, chip Square Lead / Pulse 25 / Triangle Bass, a Soft Pad, a Glass Bell and chip drums), note-accurate song rendering (`RenderSong`, with per-track Voices and Poly / Mono / Legato), polyphony in graphs (a **Notes** wire from a **Note Clip** node to an **Instrument** node: Voices 1-32, voice stealing in JUCE's order with a 5 ms fade, `Voices.h`), Standard MIDI import / export (`ImportMidi`, `ExportMidi`, via TinyMidiLoader), 16-bit WAV output and four demo songs (one an original start-up sound).
- **Tuned instruments**: 33 more, on five voice nodes (Synth Voice, FM Voice, Plucked String, Struck Voice, Drum Voice): pianos, mallets, bells, guitars, harp, basses, leads, pads, strings, brass, organ and three drum kits.
- **Songs as text (`SongFile.h`, `.nsong`)**: notes, chords, drum patterns and a mix (effects, reverb and delay sends, ducking, fades, swing, humanise), loudness in LUFS, loops without a seam, and layers rendered as files that play in step.
- **Sound effects as text (`SoundEffect.h`, `.nsfx`)**: a layered synthesiser with 21 presets, seeds and mutation. A layer can also be a
  recording: a part of a sound file, slower or faster, through the same envelope and filters. The same text gives the same samples.
- **Game playback**: voice stealing by priority, limits per sound, fades and batches exact to the sample, `MusicPlayer` (equal-power cross-fades, layers), `AudioEngine::InitOffline` / `RenderOffline` for tests.
- **Measuring and writing (`AudioAnalysis.h`, `AudioFile.h`)**: LUFS, true peak, DC, loop seam, octave bands, a look-ahead limiter, a 16-bit FLAC encoder.
- **Pluggable Engine Hooks (`AudioHooks`, `AudioLog`)**: Custom logging, virtual file system reader, profiler zones, parallel-for dispatch, world-unit scaling, and asset registries.

## Dependencies

- C++20 compiler (Visual Studio 2026 + ClangCL or MSVC on Windows x64)
- CMake 3.25+
- `miniaudio` (fetched into `vendors/miniaudio`)
- `Steam Audio SDK v4.8.1` (fetched into `vendors/steamaudio`)
- `glm` and `yaml-cpp` (installed via `vcpkg`)

## Quick Start (Windows)

```bat
scripts\install_dependencies.bat
scripts\setup_build.bat
```

Open `build\NoxAudio.slnx` in Visual Studio 2026 or JetBrains Rider, or build from the command line:

```bat
cmake --build build --config Release --parallel
build\Release\NoxAudioTest.exe
```

Pass `--msvc` to `scripts\setup_build.bat` to use the MSVC toolset instead of ClangCL.

## noxsound: sounds and songs from text

```bat
build\Release\noxsound.exe build Game\Audio
build\Release\noxsound.exe build Game\Audio --only Night
build\Release\noxsound.exe preset Laser --seed 7
build\Release\noxsound.exe list
```

`build` renders each sound of an `.nsfx` bank to `<name>.wav` and each `.nsong` to `<name>.flac` (its layers to `<name>.<layer>.flac`) beside
it, or into `--out <folder>`, and prints length, loudness, peak, DC and loop seam. `check` measures files, `mutate` varies a sound, `midi`
turns a MIDI file into a song to edit. The formats are described at the top of `SongFile.h` and `SoundEffect.h`.

## CMake Integration

```cmake
add_subdirectory(NoxAudio)
target_link_libraries(MyApp PRIVATE NoxAudio::Core)
```

Aliases `NoxAudio::Core` and `NoxAudio::NoxAudio` are provided. Set `-DNOXAUDIO_BUILD_TESTS=OFF` when embedding into a larger project.

## License

MIT License — see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
