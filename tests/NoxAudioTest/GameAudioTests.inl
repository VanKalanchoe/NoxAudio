// What a game's sound is made of: instruments in tune and stable, songs and sound effects from text, FLAC, the limiter and loudness,
// and voices, limits, cross-fades and layers on the engine rendered offline (sample-exact, no device).

namespace
{
    // The pitch of a mono sound near `expected` Hz: the peak of its correlation with sines a few cents apart (Hann-windowed).
    double CentsOff(const std::vector<float>& mono, uint32_t rate, double expected)
    {
        double best = -1.0, bestCents = 1000.0;
        for (double cents = -60.0; cents <= 60.0; cents += 2.0)
        {
            const double omega = 2.0 * 3.14159265358979 * expected * std::pow(2.0, cents / 1200.0) / rate;
            double re = 0.0, im = 0.0;
            for (size_t i = 0; i < mono.size(); ++i)
            {
                const double window = 0.5 - 0.5 * std::cos(2.0 * 3.14159265358979 * static_cast<double>(i) / static_cast<double>(mono.size()));
                re += mono[i] * window * std::cos(omega * static_cast<double>(i));
                im += mono[i] * window * std::sin(omega * static_cast<double>(i));
            }
            const double power = re * re + im * im;
            if (power > best)
            {
                best = power;
                bestCents = cents;
            }
        }
        return bestCents;
    }

    float RmsOf(const std::vector<float>& interleaved, size_t fromFrame, size_t frames)
    {
        double sum = 0.0;
        for (size_t i = fromFrame * 2; i < (fromFrame + frames) * 2 && i < interleaved.size(); ++i)
            sum += static_cast<double>(interleaved[i]) * interleaved[i];
        return static_cast<float>(std::sqrt(sum / static_cast<double>(frames * 2)));
    }

    Ref<AudioClip> NoiseClip(uint32_t frames, uint32_t seed, float level = 0.25f)
    {
        std::vector<float> samples(frames);
        uint32_t x = seed * 2654435761u + 1u;
        for (float& s : samples)
        {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            s = (static_cast<float>(x) / 2147483648.0f - 1.0f) * level;
        }
        return AudioClip::CreateFromSamples(std::move(samples), 48000, 1);
    }

    std::vector<float> Mix(uint32_t blocks)
    {
        std::vector<float> out(static_cast<size_t>(blocks) * AudioEngine::BlockFrames * 2);
        for (uint32_t b = 0; b < blocks; ++b) // (Update between the blocks, as a game's frames)
        {
            AudioEngine::Update(static_cast<float>(AudioEngine::BlockFrames) / 48000.0f);
            AudioEngine::RenderOffline(out.data() + static_cast<size_t>(b) * AudioEngine::BlockFrames * 2, 1);
        }
        return out;
    }
}

void TestInstrumentRange()
{
    // Every tuned instrument over seven octaves: finite, not silent, never far over full scale (a string loop that gains would be).
    for (const std::string& name : BuiltInInstrumentNames())
        for (int32_t key = 24; key <= 108; key += 6)
        {
            MusicSong song;
            song.Tempo = 120.0;
            MusicTrack track;
            track.Instrument = name;
            track.Notes.push_back({ 0.0, 2.0, key, 1.0f });
            song.Tracks.push_back(track);
            MusicRenderSettings settings;
            settings.MaxTailSeconds = 1.0f;
            MusicRenderResult result;
            std::string error;
            const bool rendered = RenderSong(song, settings, result, error);
            const bool quietKit = IsDrumKit(name); // (a kit has no drum on some keys)
            if (!rendered || result.Peak > 4.0f || (!quietKit && result.Peak < 0.001f))
                std::cerr << "  " << name << " key " << key << ": peak " << result.Peak << " " << error << "\n";
            CHECK(rendered);
            CHECK(result.Peak <= 4.0f);
            CHECK(quietKit || result.Peak >= 0.001f);
        }

    // In tune, low to high.
    for (const char* name : { "Harp", "Nylon Guitar", "Steel Guitar", "Pizzicato", "Banjo", "Electric Bass", "Piano", "Marimba", "Kalimba", "Strings", "Organ",
                               "Classical Guitar", "Upright Piano", "String Ensemble" })
        for (int32_t key : { 40, 52, 64, 76, 88 })
        {
            MusicSong song;
            song.Tempo = 60.0;
            MusicTrack track;
            track.Instrument = name;
            track.Notes.push_back({ 0.0, 1.0, key, 0.8f });
            song.Tracks.push_back(track);
            MusicRenderResult result;
            std::string error;
            CHECK(RenderSong(song, {}, result, error));
            std::vector<float> mono(16384, 0.0f);
            for (size_t i = 0; i < mono.size() && (i + 1200) * 2 + 1 < result.Interleaved.size(); ++i)
                mono[i] = result.Interleaved[(i + 1200) * 2] + result.Interleaved[(i + 1200) * 2 + 1];
            const double cents = CentsOff(mono, 48000, 440.0 * std::pow(2.0, (key - 69) / 12.0));
            if (std::fabs(cents) > 12.0)
                std::cerr << "  " << name << " key " << key << ": " << cents << " cents off\n";
            CHECK(std::fabs(cents) <= 12.0);
        }
}

void TestSongText()
{
    const char* text = R"(Song: Test
Tempo: 120
Swing: 0.3
Humanize: { Time: 6, Velocity: 0.1, Seed: 3 }
Loop: true
Loudness: -18
Reverb: { Decay Time: 1.5 }
Chords: { a: "Am F C G/B" }
Patterns:
  tune: "A4:1 C5:.5 D5 E5:2 | F5:1 - A5:2 | G5:4 | [G4 B4 D5]:4 |"
  low: { Chords: a, Steps: "R:1 F R' R", Low: A2 }
  beat: { Grid: 0.25, kick: "x... x... x... x...", snare: ".... X... .... X...", hat: "x.x. x.x. x.x. x.x." }
Tracks:
  - { Name: Lead, Instrument: Marimba, Volume: -4, Pan: 0.2, Reverb: -12, Play: tune }
  - { Name: Bass, Instrument: Synth Bass, Volume: -8, Play: low }
  - { Name: Drums, Instrument: Studio Kit, Play: beat*, Layer: combat }
)";
    MusicSong song;
    std::string error;
    CHECK(ParseSong(text, song, error));
    if (!error.empty())
        std::cerr << "  " << error << "\n";
    CHECK(song.Tracks.size() == 3);
    if (song.Tracks.size() != 3)
        return;
    CHECK(song.Tracks[0].Notes.size() == 10); // 4 + 2 + 1 + a chord of 3
    CHECK(song.Tracks[1].Notes.size() == 16);
    CHECK(song.Tracks[1].Notes[0].Key == 45);                                     // R of Am at A2
    CHECK(song.Tracks[1].Notes[12].Key == 47);                                    // G/B: its bass
    CHECK(song.Tracks[2].Notes.size() == 4u * (4 + 2 + 8));                       // "*": until the song ends

    // Written out and read back: the same sound.
    MusicSong again;
    CHECK(ParseSong(SongText(song), again, error));
    CHECK(again.Tracks.size() == song.Tracks.size() && again.LoopBeats == song.LoopBeats && again.Reverb == song.Reverb);
    for (size_t t = 0; t < song.Tracks.size() && t < again.Tracks.size(); ++t)
    {
        const MusicTrack& a = song.Tracks[t];
        const MusicTrack& b = again.Tracks[t];
        CHECK(a.Notes.size() == b.Notes.size() && a.GainDb == b.GainDb && a.Pan == b.Pan && a.ReverbSendDb == b.ReverbSendDb && a.Drums == b.Drums);
        for (size_t n = 0; n < a.Notes.size() && n < b.Notes.size(); ++n)
            if (a.Notes[n].Start != b.Notes[n].Start || a.Notes[n].Length != b.Notes[n].Length || a.Notes[n].Key != b.Notes[n].Key || a.Notes[n].Velocity != b.Notes[n].Velocity)
            {
                std::cerr << "  track " << t << " note " << n << ": " << a.Notes[n].Start << " " << a.Notes[n].Length << " " << a.Notes[n].Key << " " << a.Notes[n].Velocity
                          << " is read back as " << b.Notes[n].Start << " " << b.Notes[n].Length << " " << b.Notes[n].Key << " " << b.Notes[n].Velocity << "\n";
                CHECK(false);
                break;
            }
    }
    MusicRenderResult first, second, third;
    CHECK(RenderSong(song, {}, first, error));
    CHECK(RenderSong(song, {}, second, error));
    CHECK(RenderSong(again, {}, third, error));
    CHECK(first.Interleaved == second.Interleaved);
    CHECK(first.Interleaved == third.Interleaved);

    // Exactly as long as its bars, its loudness as asked, no clipping, no step where it loops.
    CHECK(first.Frames == 8u * 48000u);
    const AudioMeasurement measured = MeasureAudio(first.Interleaved, 2, 48000);
    CHECK(std::fabs(measured.LoudnessLufs + 18.0f) < 0.3f);
    CHECK(measured.TruePeakDb <= 0.0f);
    CHECK(measured.LoopSeam <= 1.0f);

    // The layers together are the mix.
    CHECK(first.Stems.size() == 2);
    float worst = 0.0f;
    for (size_t i = 0; i < first.Interleaved.size(); ++i)
    {
        float sum = 0.0f;
        for (const MusicRenderResult::Stem& stem : first.Stems)
            sum += stem.Interleaved[i];
        worst = std::max(worst, std::fabs(sum - first.Interleaved[i]));
    }
    CHECK(worst < 1.0e-5f);

    // What is wrong is named.
    CHECK(!ParseSong("Song: x\nPatterns: { a: \"C4:3 D | E:4 |\" }\nTracks: [ { Name: T, Instrument: Piano, Play: a } ]\n", song, error)); // 6 beats in a bar of 4
    CHECK(error.find("a") != std::string::npos);
    CHECK(!ParseSong("Song: x\nPatterns: { a: \"C4:4\" }\nTracks: [ { Name: T, Instrument: Piano, Play: b } ]\n", song, error));
    CHECK(error.find("'b'") != std::string::npos);
}

void TestSoundEffects()
{
        // Recordings: at their own rate, from their second, the next file in each variant; written and read back.
        {
            const std::filesystem::path folder = std::filesystem::temp_directory_path() / "NoxAudioRecordings";
            std::filesystem::create_directories(folder);
            std::string error;
            for (int f = 0; f < 2; ++f)
            {
                std::vector<float> tone(44100, 0.0f); // half a second of silence, then a quiet sine: 500 Hz and 1000 Hz
                for (size_t i = 22050; i < tone.size(); ++i)
                    tone[i] = 0.1f * std::sin(6.2831853f * (f ? 1000.0f : 500.0f) * static_cast<float>(i) / 44100.0f);
                CHECK(NoxAudio::WriteAudioFile(folder / (f ? "b.wav" : "a.wav"), tone, 1, 44100, error)); // a recording to play is written
            }
            std::ofstream(folder / "Bank.nsfx") << "Sounds:\n  Two:\n    Variants: 2\n    Loudness: -12\n    Layers:\n"
                                                   "      - { Source: Recording, File: [[a.wav, 0.5], [b.wav, 0.5]], Speed: 2, Hold: 0.1, Decay: 0.02 }\n";
            std::vector<NoxAudio::SoundEffect> bank, again;
            CHECK(NoxAudio::LoadSoundEffects(folder / "Bank.nsfx", bank, error) && bank.size() == 1); // a bank with recordings is read
            auto pitchOf = [&](const NoxAudio::SoundEffect& effect)
            {
                NoxAudio::SoundEffectResult result;
                if (!NoxAudio::RenderSoundEffect(effect, 48000, result, error))
                    return 0.0f;
                int crossings = 0;
                for (size_t i = 481; i < 4800 && i < result.Interleaved.size(); ++i)
                    crossings += result.Interleaved[i - 1] < 0.0f && result.Interleaved[i] >= 0.0f;
                return static_cast<float>(crossings) / 0.09f;
            };
            CHECK(std::fabs(pitchOf(bank[0]) - 1000.0f) < 25.0f); // a recording at twice its speed is an octave up, from its second
            NoxAudio::SoundEffect second = bank[0];
            second.Variant = 1;
            CHECK(std::fabs(pitchOf(second) - 2000.0f) < 25.0f); // the second variant takes the second recording
            CHECK((NoxAudio::ParseSoundEffects(NoxAudio::SoundEffectText(bank), again, error) && again[0].Layers[0].Files.size() == 2 &&
                      again[0].Layers[0].Files[1].Path == "b.wav" && again[0].Layers[0].Files[1].From == 0.5f && again[0].Layers[0].Speed == 2.0f)); // written and read back
            second.Layers[0].Files = { { "missing.wav", 0.0f } };
            NoxAudio::SoundEffectResult none;
            CHECK(!NoxAudio::RenderSoundEffect(second, 48000, none, error) && error.find("missing.wav") != std::string::npos); // a recording that is not there is named
            std::filesystem::remove_all(folder);
        }

    std::string error;
    for (const std::string& preset : SoundEffectPresetNames())
        for (uint32_t seed = 1; seed <= 2; ++seed)
        {
            SoundEffect effect;
            CHECK(MakeSoundEffect(preset, seed, effect));
            SoundEffectResult first, second;
            CHECK(RenderSoundEffect(effect, 48000, first, error));
            CHECK(RenderSoundEffect(effect, 48000, second, error));
            CHECK(!first.Interleaved.empty() && first.Interleaved == second.Interleaved);
            const AudioMeasurement m = MeasureAudio(first.Interleaved, first.Channels, 48000);
            CHECK(m.PeakDb <= effect.Ceiling + 0.1f);
            CHECK(std::fabs(m.Dc) < 0.002f);
            CHECK(std::fabs(m.StartStep) < 0.02f && std::fabs(m.EndStep) < 0.002f); // no click at its ends
            CHECK(std::fabs(m.EffectLoudnessLufs - effect.Loudness) < 1.0f || first.LimitedDb > 0.0f || m.PeakDb > effect.Ceiling - 0.5f);

            // Through text and back: the same sound. Mutated: another one, and the same another one every time.
            std::vector<SoundEffect> read;
            effect.Name = "Sound";
            CHECK(ParseSoundEffects(SoundEffectText({ effect }), read, error) && read.size() == 1);
            SoundEffectResult third, mutated, mutatedAgain;
            if (read.size() == 1)
                CHECK(RenderSoundEffect(read[0], 48000, third, error) && third.Interleaved.size() == first.Interleaved.size());
            CHECK(RenderSoundEffect(MutateSoundEffect(effect, 0.3f, 5), 48000, mutated, error));
            CHECK(RenderSoundEffect(MutateSoundEffect(effect, 0.3f, 5), 48000, mutatedAgain, error));
            CHECK(mutated.Interleaved == mutatedAgain.Interleaved && mutated.Interleaved != first.Interleaved);
        }

    std::vector<SoundEffect> loops;
    CHECK(ParseSoundEffects("Sounds:\n  Rain: { Stereo: true, Loop: true, Length: 2, LoopBlend: 0.5, Loudness: -24, Layers: [ { Source: PinkNoise, Sustained: true } ] }\n", loops, error));
    if (loops.size() == 1)
    {
        SoundEffectResult rain;
        CHECK(RenderSoundEffect(loops[0], 48000, rain, error) && rain.Frames == 96000 && rain.Channels == 2);
        CHECK(MeasureAudio(rain.Interleaved, 2, 48000).LoopSeam <= 1.0f);
    }
}

void TestFlacAndFinishing()
{
    // FLAC read back through the clip loader: every 16-bit sample as it was, no more and no fewer.
    std::vector<float> samples;
    for (uint32_t i = 0; i < 20011; ++i)
    {
        samples.push_back(static_cast<float>(std::lround(12000.0 * std::sin(i * 0.031) + 3000.0 * std::sin(i * 0.77))) / 32768.0f);
        samples.push_back(static_cast<float>(static_cast<int32_t>((i * 7919u) % 20001u) - 10000) / 32768.0f);
    }
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "noxaudio_test.flac";
    std::string error;
    CHECK(WriteFlac16(path, samples, 2, 44100, error));
    if (const auto clip = AudioClip::Load(path, AudioLoadType::DecompressOnLoad))
    {
        CHECK(clip->GetSampleRate() == 44100 && clip->GetChannels() == 2 && clip->GetFrameCount() == 20011);
        float worst = 0.0f;
        for (size_t i = 0; i < samples.size() && i < clip->GetSamples().size(); ++i)
            worst = std::max(worst, std::fabs(samples[i] - clip->GetSamples()[i]));
        CHECK(worst < 0.5f / 32768.0f);
    }
    else
        CHECK(false);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    // A full-scale 997 Hz sine in both channels: -0.69 + 10 log10(2 x 0.5) + the K-weighting's +0.69 at 1 kHz = 0 LUFS (EBU Tech 3341).
    std::vector<float> sine(48000 * 4);
    for (size_t i = 0; i < sine.size() / 2; ++i)
        sine[i * 2] = sine[i * 2 + 1] = static_cast<float>(std::sin(2.0 * 3.14159265358979 * 997.0 * static_cast<double>(i) / 48000.0)) * 0.1f;
    CHECK(std::fabs(MeasureAudio(sine, 2, 48000).LoudnessLufs + 20.0f) < 0.1f);

    // The limiter: never over its ceiling, and what is quiet stays as it was.
    std::vector<float> loud = sine;
    for (size_t i = 48000; i < 50000; ++i)
        loud[i] *= 25.0f;
    CHECK(LimitPeaks(loud, 2, 48000, -1.0f, false) > 6.0f);
    float peak = 0.0f;
    for (float v : loud)
        peak = std::max(peak, std::fabs(v));
    CHECK(peak <= std::pow(10.0f, -1.0f / 20.0f) + 1.0e-4f);
    CHECK(std::fabs(loud[1000] - sine[1000]) < 1.0e-6f);
}

void TestVoicesOffline()
{
    AudioEngine::Shutdown();
    AudioEngine::InitOffline(48000);
    CHECK(AudioEngine::IsAvailable());

    // A delay to the frame, and sounds of a batch on one frame.
    AudioPlayDesc desc;
    desc.Clip = AudioClip::CreateFromSamples(std::vector<float>(4800, 0.5f), 48000, 1);
    desc.Delay = 1000.0f / 48000.0f;
    const AudioVoiceHandle late = AudioEngine::Play(desc);
    CHECK(late != 0 && AudioEngine::IsPlaying(late));
    std::vector<float> out = Mix(8);
    size_t first = 0;
    while (first < out.size() / 2 && std::fabs(out[first * 2]) < 1.0e-6f)
        ++first;
    CHECK(first == 1000);
    Mix(30);
    CHECK(!AudioEngine::IsPlaying(late));

    // A dead handle does nothing, and never reaches the voice that has its place now.
    desc.Delay = 0.0f;
    desc.Loop = true;
    const AudioVoiceHandle alive = AudioEngine::Play(desc);
    Mix(4);
    AudioEngine::Stop(late);
    AudioEngine::SetVolume(late, 0.0f);
    AudioEngine::SetPitch(late, 3.0f);
    AudioEngine::Stop(0);
    out = Mix(4);
    CHECK(AudioEngine::IsPlaying(alive) && RmsOf(out, 512, 256) > 0.2f);

    // Stopped with a fade: no step anywhere. Stopped while paused: gone, not waiting.
    AudioEngine::Stop(alive, 0.02f);
    out = Mix(8);
    float step = 0.0f;
    for (size_t i = 2; i < out.size(); ++i)
        step = std::max(step, std::fabs(out[i] - out[i - 2]));
    CHECK(step < 0.01f);
    CHECK(!AudioEngine::IsPlaying(alive));
    const AudioVoiceHandle paused = AudioEngine::Play(desc);
    Mix(2);
    AudioEngine::SetPaused(paused, true);
    Mix(4);
    AudioEngine::Stop(paused);
    Mix(4);
    CHECK(!AudioEngine::IsPlaying(paused));

    // At most so many at once, and not two in one instant.
    AudioPlayDesc hit;
    hit.Clip = NoiseClip(48000, 3);
    hit.SoundAsset = 77;
    hit.Sound.MaxCount = 3;
    hit.Sound.Rule = AudioConcurrencyRule::StopOldest;
    std::vector<AudioVoiceHandle> hits;
    for (int i = 0; i < 6; ++i)
    {
        hits.push_back(AudioEngine::Play(hit));
        Mix(4);
    }
    int playing = 0;
    for (AudioVoiceHandle h : hits)
        playing += AudioEngine::IsPlaying(h) ? 1 : 0;
    CHECK(playing == 3 && AudioEngine::IsPlaying(hits.back()) && !AudioEngine::IsPlaying(hits.front()));
    hit.SoundAsset = 78;
    hit.Sound.MaxCount = 0;
    hit.Sound.RetriggerTime = 0.05f;
    const AudioVoiceHandle once = AudioEngine::Play(hit);
    const AudioVoiceHandle twice = AudioEngine::Play(hit);
    CHECK(once != 0 && !AudioEngine::IsPlaying(twice));
    Mix(12); // (64 ms)
    CHECK(AudioEngine::IsPlaying(AudioEngine::Play(hit)));

    // Every voice taken: a more important sound still gets one, a less important one does not take it back.
    AudioEngine::StopGroup(AudioVoiceGroup::Game);
    Mix(8);
    AudioPlayDesc many;
    many.Clip = NoiseClip(48000 * 4, 4, 0.01f);
    many.Loop = true;
    for (uint32_t i = 0; i < AudioEngine::MaxVoices + 8; ++i)
        AudioEngine::Play(many);
    Mix(2);
    many.Sound.Priority = 50.0f;
    const AudioVoiceHandle important = AudioEngine::Play(many);
    CHECK(important != 0);
    Mix(4);
    CHECK(AudioEngine::IsPlaying(important));
    many.Sound.Priority = 0.1f;
    AudioEngine::Play(many);
    Mix(4);
    CHECK(AudioEngine::IsPlaying(important));
    CHECK(AudioEngine::GetStats().StolenVoices > 0);
    AudioEngine::StopGroup(AudioVoiceGroup::Game);
    Mix(8);
    AudioEngine::Shutdown();
}

void TestMusicPlayer()
{
    AudioEngine::Shutdown();
    AudioEngine::InitOffline(48000);

    // Two pieces of unrelated noise: through the cross-fade the power holds (a linear one would dip by 3 dB).
    MusicPiece one, two;
    one.Name = "One";
    one.Layers = { { "", NoiseClip(48000 * 3, 11), 1.0f } };
    two.Name = "Two";
    two.Layers = { { "", NoiseClip(48000 * 3, 12), 1.0f } };
    MusicPlayer music;
    CHECK(music.Play(one, 0.0f));
    std::vector<float> before = Mix(94);
    CHECK(music.Current() == "One" && music.IsPlaying());
    CHECK(music.Play(two, 1.0f));
    CHECK(music.Current() == "Two");
    std::vector<float> during = Mix(188);
    const float level = RmsOf(before, 12000, 12000);
    float lowest = 100.0f, highest = -100.0f;
    for (size_t at = 0; at + 4800 <= 48000; at += 4800)
    {
        const float db = 20.0f * std::log10(RmsOf(during, at, 4800) / level);
        lowest = std::min(lowest, db);
        highest = std::max(highest, db);
    }
    if (lowest < -0.6f || highest > 0.6f)
        std::cerr << "  cross-fade between " << lowest << " and " << highest << " dB\n";
    CHECK(lowest > -0.6f && highest < 0.6f);
    Mix(2);
    CHECK(AudioEngine::GetStats().Voices == 1); // the first one has ended

    // Layers: the second is the first turned round, so in step they cancel to nothing -- a single frame apart they would not.
    std::vector<float> samples = NoiseClip(48000, 13)->GetSamples();
    std::vector<float> turned = samples;
    for (float& s : turned)
        s = -s;
    MusicPiece layered;
    layered.Name = "Layered";
    layered.Layers = { { "", AudioClip::CreateFromSamples(samples, 48000, 1), 1.0f }, { "combat", AudioClip::CreateFromSamples(turned, 48000, 1), 0.0f } };
    CHECK(music.Play(layered, 0.0f));
    std::vector<float> base = Mix(60);
    CHECK(RmsOf(base, 6000, 6000) > 0.05f);
    CHECK(music.HasLayer("combat") && !music.HasLayer("boss") && !music.SetLayer("boss", 1.0f, 0.0f));
    CHECK(music.SetLayer("combat", 1.0f, 0.25f));
    Mix(60);
    std::vector<float> together = Mix(400); // (over the loop's end twice)
    CHECK(RmsOf(together, 0, together.size() / 2) < 1.0e-4f);
    CHECK(std::fabs(music.GetLayer("combat") - 1.0f) < 1.0e-3f);

    // Paused it is silent and keeps its place; stopped it is gone.
    music.SetLayer("combat", 0.0f, 0.0f);
    Mix(8);
    music.SetPaused(true);
    Mix(8);
    CHECK(RmsOf(Mix(20), 0, 20 * AudioEngine::BlockFrames) < 1.0e-5f);
    music.SetPaused(false);
    Mix(8);
    CHECK(RmsOf(Mix(20), 0, 20 * AudioEngine::BlockFrames) > 0.05f);
    music.Stop(0.1f);
    Mix(40);
    CHECK(!music.IsPlaying() && music.Current().empty() && AudioEngine::GetStats().Voices == 0);
    AudioEngine::Shutdown();
}
