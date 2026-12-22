// Polyphony tests (step 2c): the Notes wire, Note Clip, Instrument (Voices, Mode Poly / Mono / Legato, voice stealing with a
// fade), RenderSong's voice limit, and that songs without stealing render exactly as before. Included by main.cpp inside its
// anonymous namespace after MixerTests.inl: uses CHECK, MixerTestGraph and RenderGraphBlocks.

    // RenderSong as it was before voice limits (one graph instance per note, summed in note order, the silent end trimmed): the
    // reference the new RenderSong must match sample for sample when no voice is stolen.
    bool ReferenceRenderSong(const MusicSong& song, float rate, std::vector<float>& out)
    {
        out.clear();
        std::vector<float> mix;
        for (size_t t = 0; t < song.Tracks.size(); ++t)
        {
            const MusicTrack& track = song.Tracks[t];
            if (track.Mute)
                continue;
            const float gain = AudioDSP::DbToGain(track.GainDb);
            const double angle = (std::clamp(track.Pan, -1.0f, 1.0f) + 1.0) * 3.14159265358979323846 / 4.0;
            const float left = gain * static_cast<float>(std::cos(angle) * std::sqrt(2.0));
            const float right = gain * static_cast<float>(std::sin(angle) * std::sqrt(2.0));
            for (size_t n = 0; n < track.Notes.size(); ++n)
            {
                const MusicNote& note = track.Notes[n];
                const std::string name = track.Drums ? ChipDrumForKey(note.Key) : track.Instrument;
                if (name.empty())
                    continue;
                NodeGraph graph;
                if (!MakeBuiltInInstrument(name, graph))
                    return false;
                std::vector<AssetHandle> missing;
                std::string error;
                auto program = AudioGraphProgram::Build(graph, missing, error);
                if (!program)
                    return false;
                const int32_t frequency = program->FindParameter(kInstrumentFrequency), velocity = program->FindParameter(kInstrumentVelocity);
                const int32_t noteOn = program->FindParameter(kInstrumentNoteOn), noteOff = program->FindParameter(kInstrumentNoteOff);
                const uint64_t start = static_cast<uint64_t>(std::llround(std::max(0.0, song.BeatsToSeconds(note.Start)) * rate));
                const uint64_t length = std::max<uint64_t>(1, static_cast<uint64_t>(std::llround(song.BeatsToSeconds(note.Length) * rate)));
                const uint64_t off = start + length;
                const uint64_t last = off + static_cast<uint64_t>(4.0f * rate);
                AudioGraphInstance voice(program, rate, static_cast<uint32_t>(t * 1000003u + n * 7919u + 1u), nullptr);
                voice.SetParameter(frequency, 440.0f * std::exp2((static_cast<float>(note.Key) - 69.0f) / 12.0f));
                voice.SetParameter(velocity, std::clamp(note.Velocity, 0.0f, 1.0f));
                voice.FireParameter(noteOn, 0);
                bool offSent = noteOff < 0;
                uint32_t quiet = 0;
                for (uint64_t at = start; at < last; at += kAudioGraphBlockFrames)
                {
                    if (!offSent && off < at + kAudioGraphBlockFrames)
                    {
                        voice.FireParameter(noteOff, static_cast<uint32_t>(off - at));
                        offSent = true;
                    }
                    const bool alive = voice.Process();
                    if (mix.size() < (at + kAudioGraphBlockFrames) * 2)
                        mix.resize((at + kAudioGraphBlockFrames) * 2, 0.0f);
                    const bool forcedStop = at + kAudioGraphBlockFrames >= last;
                    float peak = 0.0f;
                    float* target = mix.data() + at * 2;
                    for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
                    {
                        const float fade = forcedStop ? 1.0f - static_cast<float>(i + 1) / kAudioGraphBlockFrames : 1.0f;
                        const float l = voice.Left()[i] * fade, r = voice.Right()[i] * fade;
                        target[i * 2] += l * left;
                        target[i * 2 + 1] += r * right;
                        peak = std::max(peak, std::max(std::fabs(l), std::fabs(r)));
                    }
                    if (!alive)
                        break;
                    if (at + kAudioGraphBlockFrames > off)
                    {
                        quiet = peak < 1.0e-4f ? quiet + 1 : 0;
                        if (quiet >= 4)
                            break;
                    }
                }
            }
        }
        size_t frames = mix.size() / 2;
        while (frames > 0 && std::fabs(mix[frames * 2 - 2]) < 1.0e-5f && std::fabs(mix[frames * 2 - 1]) < 1.0e-5f)
            --frames;
        frames = std::min(mix.size() / 2, frames + static_cast<size_t>(rate * 0.25));
        mix.resize(frames * 2);
        out = std::move(mix);
        return true;
    }

    bool SameBits(const std::vector<float>& a, const std::vector<float>& b)
    {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
    }

    MusicSong OneTrackSong(const std::string& instrument, std::vector<MusicNote> notes, int32_t voices = kDefaultVoices, VoiceMode mode = VoiceMode::Poly)
    {
        MusicSong song;
        song.Tempo = 120.0;
        MusicTrack track;
        track.Name = "Test";
        track.Instrument = instrument;
        track.Voices = voices;
        track.Mode = mode;
        track.Notes = std::move(notes);
        song.Tracks.push_back(std::move(track));
        return song;
    }

    std::vector<float> RenderSongLeft(const MusicSong& song, MusicRenderResult* outResult = nullptr)
    {
        MusicRenderSettings settings;
        MusicRenderResult result;
        std::string error;
        if (!RenderSong(song, settings, result, error))
        {
            std::cerr << "  RenderSong: " << error << "\n";
            return {};
        }
        std::vector<float> left(result.Frames);
        for (uint32_t i = 0; i < result.Frames; ++i)
            left[i] = result.Interleaved[i * 2];
        if (outResult)
            *outResult = std::move(result);
        return left;
    }

    // Note Clip (its Note List) -> Instrument -> Output; `blocks` blocks of the left channel. The Instrument's Instrument property
    // is an index into its choices: "Graph", "Chip Drums", then BuiltInInstrumentNames().
    int32_t InstrumentChoice(const std::string& name)
    {
        if (name == "Graph")
            return 0;
        if (name == "Chip Drums")
            return 1;
        const std::vector<std::string> names = BuiltInInstrumentNames();
        return 2 + static_cast<int32_t>(std::find(names.begin(), names.end(), name) - names.begin());
    }

    std::vector<float> RenderClip(const std::string& instrument, const std::string& notes, int32_t voices, VoiceMode mode, uint32_t blocks)
    {
        MixerTestGraph g;
        const uint32_t clip = g.Add("Note Clip", { { "Note List", notes } });
        const uint32_t player = g.Add("Instrument", { { "Instrument", InstrumentChoice(instrument) }, { "Voices", voices },
                                                      { "Mode", static_cast<int32_t>(mode) } });
        g.Link(clip, 0, player, 0);
        g.Link(player, 0, g.Graph.OutputNode, 0);
        g.Link(player, 1, g.Graph.OutputNode, 1);
        return RenderGraphBlocks(g.Graph, blocks).Left;
    }

    float MaxDifference(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0, size_t to = SIZE_MAX)
    {
        if (to == SIZE_MAX ? a.size() != b.size() : std::min(a.size(), b.size()) < to)
            return 1e9f; // (a whole comparison needs equal lengths; a range must be inside both)
        float worst = 0.0f;
        for (size_t i = from; i < std::min(to, a.size()); ++i)
            worst = std::max(worst, std::fabs(a[i] - b[i]));
        return worst;
    }

    float MaxStep(const std::vector<float>& x, size_t from = 1, size_t to = SIZE_MAX)
    {
        float worst = 0.0f;
        for (size_t i = std::max<size_t>(from, 1); i < std::min(to, x.size()); ++i)
            worst = std::max(worst, std::fabs(x[i] - x[i - 1]));
        return worst;
    }

    std::vector<float> Sum(const std::vector<std::vector<float>>& parts)
    {
        std::vector<float> out(parts.empty() ? 0 : parts[0].size(), 0.0f);
        for (const auto& part : parts)
            for (size_t i = 0; i < std::min(out.size(), part.size()); ++i)
                out[i] += part[i];
        return out;
    }

    float ResidualDb(const std::vector<float>& a, const std::vector<float>& b) // of a - b under b
    {
        double difference = 0.0, whole = 1e-20;
        for (size_t i = 0; i < std::max(a.size(), b.size()); ++i)
        {
            const double x = i < a.size() ? a[i] : 0.0f, y = i < b.size() ? b[i] : 0.0f;
            difference += (x - y) * (x - y);
            whole += y * y;
        }
        return static_cast<float>(10.0 * std::log10(difference / whole + 1e-20));
    }

    // An instrument whose effects run once per track instead of once per note. Its chorus and reverb move inside, now all notes
    // together: not the same samples, but the same sound, so loudness and octave bands are compared.
    void CheckSharedEffects(const std::string& name, const std::vector<float>& shared, const std::vector<float>& perNote)
    {
        const float loudness = MeasureAudio(shared, 2, 48000).LoudnessLufs - MeasureAudio(perNote, 2, 48000).LoudnessLufs;
        const std::vector<float> a = MeasureOctaveBands(shared, 2, 48000), b = MeasureOctaveBands(perNote, 2, 48000);
        const float loudest = *std::max_element(b.begin(), b.end());
        float worst = 0.0f;
        for (size_t i = 0; i < b.size(); ++i)
            if (b[i] > loudest - 40.0f)
                worst = std::max(worst, std::fabs(a[i] - b[i]));
        std::cout << "  effects once per track, " << name << ": level " << loudness << " dB, octave bands within " << worst << " dB, samples "
                  << ResidualDb(shared, perNote) << " dB\n";
        CHECK(std::fabs(loudness) < 0.5f);
        CHECK(worst < 1.5f);
    }

    void TestPolyphony()
    {
        std::cout << "[Test] Polyphony: Notes wire, Note Clip, Instrument voices / stealing / Mono / Legato, RenderSong voice limits...\n";
        const float rate = 48000.0f;
        const size_t B = kAudioGraphBlockFrames;
        const size_t beat = static_cast<size_t>(rate / 2); // 120 BPM
        const size_t fade = static_cast<size_t>(std::lround(kStealFadeSeconds * rate));

        // 1. The stealing choice (JUCE's order): same key; else the oldest released; else the oldest that is not the lowest or the
        //    highest held note; else the highest held (the lowest goes last).
        {
            const VoiceCandidate sameKey[] = { { 60, true, 0 }, { 64, true, 1 }, { 67, true, 2 } };
            CHECK(ChooseVoiceToSteal(sameKey, 3, 64) == 1);
            const VoiceCandidate released[] = { { 60, true, 0 }, { 64, true, 1 }, { 67, false, 2 }, { 72, true, 3 } };
            CHECK(ChooseVoiceToSteal(released, 4, 76) == 2);
            const VoiceCandidate middle[] = { { 64, true, 0 }, { 60, true, 1 }, { 67, true, 2 }, { 72, true, 3 } };
            CHECK(ChooseVoiceToSteal(middle, 4, 76) == 0); // 60 (low) and 72 (top) kept: the oldest of 64 / 67
            const VoiceCandidate two[] = { { 60, true, 0 }, { 67, true, 1 } };
            CHECK(ChooseVoiceToSteal(two, 2, 72) == 1); // only kept notes: the top goes, the bass stays
            const VoiceCandidate one[] = { { 60, true, 0 } };
            CHECK(ChooseVoiceToSteal(one, 1, 72) == 0);
            CHECK(ChooseVoiceToSteal(one, 0, 72) == -1);
        }

        // 2. Note List text: names, numbers, velocity; sorted; mistakes named.
        {
            std::vector<MusicNote> notes;
            std::string error;
            CHECK(ParseNoteClipText("1 0.5 E4 0.6; 0 1 C4\n0 1 67", notes, error));
            CHECK(notes.size() == 3 && notes[0].Key == 60 && notes[1].Key == 67 && notes[2].Key == 64 && notes[2].Velocity == 0.6f &&
                  notes[0].Velocity == 0.8f && notes[2].Start == 1.0 && notes[2].Length == 0.5);
            CHECK(ParseNoteClipText("0 1 F#3; 0 1 Bb2; 0 1 A4", notes, error) && notes[0].Key == 54 && notes[1].Key == 46 && notes[2].Key == 69);
            CHECK(!ParseNoteClipText("0 1 C4; 0 x E4", notes, error) && notes.size() == 1 && error.find("Note 2") != std::string::npos);
            std::vector<MusicNote> again;
            CHECK(ParseNoteClipText(NoteClipText({ { 0.5, 1.25, 61, 0.5f } }), again, error) && again.size() == 1 && again[0].Key == 61 &&
                  again[0].Start == 0.5 && again[0].Length == 1.25 && again[0].Velocity == 0.5f);
            CHECK(NoteClipLoopBeats({ { 0.0, 5.0, 60, 0.8f } }) == 8.0 && NoteClipLoopBeats({}) == 4.0);
            CHECK(MusicKeyName(60) == "C4" && MusicKeyName(70) == "A#4");
        }

        // 3. RenderSong without stealing is the old renderer, bit for bit (instruments whose effects run once per track: see 3b): one note of every melodic instrument, a chord, the
        //    drums, and every test song (none of them goes over 8 voices on a track).
        {
            std::vector<MusicSong> songs;
            for (const std::string& name : BuiltInInstrumentNames())
                songs.push_back(OneTrackSong(name, { { 0.25, 1.0, name.rfind("Chip", 0) == 0 ? 45 : 64, 0.7f } }));
            songs.push_back(OneTrackSong("Soft Pad", { { 0.0, 2.0, 60, 0.8f }, { 0.0, 2.0, 64, 0.8f }, { 0.0, 2.0, 67, 0.8f }, { 0.5, 1.0, 72, 0.6f } }));
            for (const std::string& name : DemoSongNames())
            {
                MusicSong song;
                MakeDemoSong(name, song);
                songs.push_back(std::move(song));
            }
            for (const MusicSong& song : songs)
            {
                MusicRenderSettings settings;
                MusicRenderResult result;
                std::string error;
                std::vector<float> reference;
                const bool rendered = RenderSong(song, settings, result, error);
                CHECK(rendered && ReferenceRenderSong(song, rate, reference));
                CHECK(result.StolenVoices == 0);
                const bool shared = std::any_of(song.Tracks.begin(), song.Tracks.end(), [](const MusicTrack& track)
                    { return track.Instrument == "Soft Pad" || track.Instrument == "Glass Bell"; });
                if (shared)
                {
                    CheckSharedEffects(song.Name + " " + song.Tracks[0].Instrument, result.Interleaved, reference);
                    continue;
                }
                // (one Body for the whole track: it does not change with time, so only rounding and the ends of its ringing differ)
                const std::string& instrument = song.Tracks[0].Instrument;
                if (instrument == "Classical Guitar" || instrument == "Upright Piano" || instrument == "String Ensemble")
                {
                    const double residual = ResidualDb(result.Interleaved, reference);
                    std::cout << "  one body for the track, " << instrument << ": " << residual << " dB difference\n";
                    CHECK(residual < -60.0);
                    continue;
                }
                CHECK(SameBits(result.Interleaved, reference));
                if (!SameBits(result.Interleaved, reference))
                    std::cerr << "  song \"" << song.Name << "\" (" << (song.Tracks.empty() ? "" : song.Tracks[0].Instrument)
                              << ") differs from the old renderer; stolen " << result.StolenVoices << "\n";
            }
        }

        // 4. Instrument node: a chord sounds as its notes added (each voice its own instance of the instrument).
        const uint32_t blocks = static_cast<uint32_t>(2 * beat / B + 4);
        {
            const std::vector<float> chord = RenderClip("Square Lead", "0 1 C4; 0 1 E4; 0 1 G4", 8, VoiceMode::Poly, blocks);
            const std::vector<float> sum = Sum({ RenderClip("Square Lead", "0 1 C4", 8, VoiceMode::Poly, blocks),
                                                 RenderClip("Square Lead", "0 1 E4", 8, VoiceMode::Poly, blocks),
                                                 RenderClip("Square Lead", "0 1 G4", 8, VoiceMode::Poly, blocks) });
            CHECK(chord.size() == blocks * B && MaxDifference(chord, sum) < 1e-5f);
            float peak = 0.0f;
            for (float v : chord)
                peak = std::max(peak, std::fabs(v));
            CHECK(peak > 0.05f);
        }

        // 5. A voice is the instrument's graph exactly: the Instrument node's note equals the built-in instrument played on its own
        //    (Note On at the note's frame, Note Off at its end), release tail included (Glass Bell rings on after Note Off: a
        //    Note Off never cuts it).
        {
            const size_t onFrame = beat / 4; // 0.25 beat: frame 6000 (block 23, frame 112)
            const std::vector<float> node = RenderClip("Glass Bell", "0.25 0.25 A4 0.7", 8, VoiceMode::Poly, blocks);
            NodeGraph graph;
            MakeBuiltInInstrument("Glass Bell", graph);
            std::vector<AssetHandle> missing;
            std::string error;
            auto program = AudioGraphProgram::Build(graph, missing, error);
            CHECK(program != nullptr);
            std::vector<float> alone;
            if (program)
            {
                // (an instance restarted from a used one, as the node's pooled voices are)
                AudioGraphInstance instance(program, rate, 99, nullptr);
                for (int i = 0; i < 3; ++i)
                    instance.Process();
                bool started = false;
                for (uint32_t b = 0; b < blocks; ++b)
                {
                    const size_t at = b * B;
                    if (!started && onFrame < at + B)
                    {
                        // The node's voice seeds differ; the bell has no noise, so only the frames must match.
                        instance.Restart(5);
                        instance.SetParameter(program->FindParameter(kInstrumentFrequency), 440.0f);
                        instance.SetParameter(program->FindParameter(kInstrumentVelocity), 0.7f);
                        instance.FireParameter(program->FindParameter(kInstrumentNoteOn), static_cast<uint32_t>(onFrame - at));
                        started = true;
                    }
                    const size_t offFrame = onFrame + beat / 4;
                    if (offFrame >= at && offFrame < at + B)
                        instance.FireParameter(program->FindParameter(kInstrumentNoteOff), static_cast<uint32_t>(offFrame - at));
                    instance.Process();
                    alone.insert(alone.end(), instance.Left(), instance.Left() + B);
                }
            }
            CHECK(MaxDifference(node, alone) < 1e-6f);
            float tail = 0.0f;
            for (size_t i = onFrame + beat / 4 + B; i < node.size(); ++i)
                tail = std::max(tail, std::fabs(node[i]));
            CHECK(tail > 0.01f); // still ringing after its Note Off
        }

        // 6. Restart is a new instance: every built-in instrument, restarted after playing a note, plays the next note exactly as
        //    a fresh instance (its effects cleared through the Restart hook, nothing left from the note before).
        for (const std::string& name : BuiltInInstrumentNames())
        {
            NodeGraph graph;
            MakeBuiltInInstrument(name, graph);
            std::vector<AssetHandle> missing;
            std::string error;
            auto program = AudioGraphProgram::Build(graph, missing, error);
            if (!program)
            {
                CHECK(program != nullptr);
                continue;
            }
            auto play = [&](AudioGraphInstance& instance)
            {
                std::vector<float> out;
                instance.SetParameter(program->FindParameter(kInstrumentFrequency), 330.0f);
                instance.FireParameter(program->FindParameter(kInstrumentNoteOn), 17);
                for (int b = 0; b < 60; ++b)
                {
                    if (b == 40)
                        instance.FireParameter(program->FindParameter(kInstrumentNoteOff), 3);
                    instance.Process();
                    out.insert(out.end(), instance.Left(), instance.Left() + B);
                    out.insert(out.end(), instance.Right(), instance.Right() + B);
                }
                return out;
            };
            AudioGraphInstance fresh(program, rate, 1234, nullptr);
            const std::vector<float> first = play(fresh);
            AudioGraphInstance reused(program, rate, 77, nullptr);
            play(reused);
            reused.Restart(1234);
            const std::vector<float> second = play(reused);
            CHECK(SameBits(first, second));
            if (!SameBits(first, second))
                std::cerr << "  " << name << ": a restarted instance plays differently from a new one\n";
        }

        // 6b. Every effect type: Restart after playing makes it sound as a new one (any instrument graph may hold any effect).
        for (uint32_t type = 0; type < static_cast<uint32_t>(AudioEffectType::Count); ++type)
        {
            if (static_cast<AudioEffectType>(type) == AudioEffectType::AcousticReverb)
                continue; // (the engine's: Steam Audio at the listener, not in instrument graphs)
            auto play = [&](AudioEffect& effect, uint32_t seed)
            {
                std::vector<float> out;
                uint32_t noise = seed;
                for (int b = 0; b < 40; ++b)
                {
                    float l[kAudioGraphBlockFrames], r[kAudioGraphBlockFrames];
                    for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
                    {
                        noise = noise * 1664525u + 1013904223u;
                        l[i] = 0.5f * std::sin(0.03f * static_cast<float>(b * kAudioGraphBlockFrames + i)) + 0.1f * ((noise >> 9) * (1.0f / 8388608.0f) - 1.0f);
                        r[i] = 0.7f * l[i];
                    }
                    effect.Process(l, r, kAudioGraphBlockFrames);
                    out.insert(out.end(), l, l + kAudioGraphBlockFrames);
                    out.insert(out.end(), r, r + kAudioGraphBlockFrames);
                }
                return out;
            };
            auto fresh = CreateAudioEffect(static_cast<AudioEffectType>(type), rate);
            auto reused = CreateAudioEffect(static_cast<AudioEffectType>(type), rate);
            if (!fresh || !reused)
                continue;
            const std::vector<float> first = play(*fresh, 3);
            // The reused one plays with other settings first (its smoothing moves), then gets the same settings back.
            const AudioEffectInfo& info = GetAudioEffectInfo(static_cast<AudioEffectType>(type));
            std::vector<float> settings(info.Parameters.size());
            for (uint32_t i = 0; i < info.Parameters.size(); ++i)
            {
                settings[i] = reused->GetParameter(i);
                const AudioEffectParameterInfo& parameter = info.Parameters[i];
                reused->SetParameter(i, parameter.Options.empty() ? parameter.Min + 0.3f * (parameter.Max - parameter.Min) : settings[i]);
            }
            play(*reused, 11);
            for (uint32_t i = 0; i < settings.size(); ++i)
                reused->SetParameter(i, settings[i]);
            reused->Restart();
            const std::vector<float> second = play(*reused, 3);
            CHECK(SameBits(first, second));
            if (!SameBits(first, second))
                std::cerr << "  effect " << GetAudioEffectInfo(static_cast<AudioEffectType>(type)).Name << ": Restart does not sound as new\n";
        }

        // 7. Voices: 2 voices, a C - E - G chord: G takes E's voice (C is the lowest held note and stays; with two held notes the
        //    higher gives way), E fades out over kStealFadeSeconds from G's start with no step bigger than the notes' own.
        {
            const std::vector<float> two = RenderClip("Triangle Bass", "0 1 C3; 0 1 E3; 0.5 1 G3", 2, VoiceMode::Poly, blocks);
            const std::vector<float> c = RenderClip("Triangle Bass", "0 1 C3", 8, VoiceMode::Poly, blocks);
            const std::vector<float> e = RenderClip("Triangle Bass", "0 1 E3", 8, VoiceMode::Poly, blocks);
            const std::vector<float> g = RenderClip("Triangle Bass", "0.5 1 G3", 8, VoiceMode::Poly, blocks);
            const size_t steal = beat / 2;
            // Before G: C + E. From G's start: C + G + E faded (linear, 1 -> 0 over the fade); after the fade: C + G only.
            std::vector<float> expected = Sum({ c, g });
            for (size_t i = 0; i < e.size(); ++i)
            {
                const float gain = i < steal ? 1.0f : (i - steal < fade ? 1.0f - static_cast<float>(i - steal + 1) / static_cast<float>(fade) : 0.0f);
                expected[i] += e[i] * gain;
            }
            CHECK(MaxDifference(two, expected) < 2e-5f);
            CHECK(MaxDifference(two, Sum({ c, g }), steal + fade, two.size()) < 1e-5f); // E is gone (not kept as a third voice)
            const float natural = std::max({ MaxStep(c), MaxStep(e), MaxStep(g) });
            CHECK(MaxStep(two, steal - 8, steal + fade + 8) < 2.0f * natural + 0.01f); // no click where E gives way
        }

        // 8. Released voices go first: 2 voices, C (short: released at 0.25 beat, 5 ms into its 40 ms release) and E held, then G
        //    at 0.26 beat: C gives way although E is the higher held note.
        {
            const size_t steal = beat * 26 / 100;
            const std::vector<float> c = RenderClip("Triangle Bass", "0 0.25 C3", 8, VoiceMode::Poly, blocks);
            float ringing = 0.0f;
            for (size_t i = steal - 64; i < steal; ++i)
                ringing = std::max(ringing, std::fabs(c[i]));
            CHECK(ringing > 0.01f); // (C still sounds when G starts: the choice matters)
            const std::vector<float> out = RenderClip("Triangle Bass", "0 0.25 C3; 0 1 E3; 0.26 1 G3", 2, VoiceMode::Poly, blocks);
            const std::vector<float> expected = Sum({ RenderClip("Triangle Bass", "0 1 E3", 8, VoiceMode::Poly, blocks),
                                                      RenderClip("Triangle Bass", "0.26 1 G3", 8, VoiceMode::Poly, blocks) });
            CHECK(MaxDifference(out, expected, steal + fade, out.size()) < 1e-5f);
        }

        // 9. A finished voice is free: Voices 1, a short note that has rung out long before the next one: nothing is faded.
        {
            const std::vector<float> out = RenderClip("Triangle Bass", "0 0.1 C3; 1.5 0.2 E3", 1, VoiceMode::Poly, blocks);
            const std::vector<float> expected = Sum({ RenderClip("Triangle Bass", "0 0.1 C3", 8, VoiceMode::Poly, blocks),
                                                      RenderClip("Triangle Bass", "1.5 0.2 E3", 8, VoiceMode::Poly, blocks) });
            CHECK(MaxDifference(out, expected) < 1e-6f);
        }

        // 9b. Voices Sounding (the Instrument's Int output) counts the voices: a 1 kHz square gated by "Voices Sounding > B" makes it
        //     audible. A note's voice is counted while it plays and rings, and freed after; a chord on 2 voices never counts 3.
        auto gatedByCount = [&](const std::string& notes, int32_t voices, float above, uint32_t blockCount, const char* instrument = "Triangle Bass")
        {
            MixerTestGraph g;
            const uint32_t clip = g.Add("Note Clip", { { "Note List", notes } });
            const uint32_t player = g.Add("Instrument", { { "Instrument", InstrumentChoice(instrument) }, { "Voices", voices } });
            const uint32_t toFloat = g.Add("Int To Float");
            const uint32_t compare = g.Add("Compare", { { "B", above } });
            const uint32_t square = g.Add("Oscillator", { { "Frequency", 1000.0f }, { "Waveform", int32_t(2) } });
            g.Link(clip, 0, player, 0);
            g.Link(player, 2, toFloat, 0);
            g.Link(toFloat, 0, compare, 0);
            g.Link(compare, 0, square, 0);
            g.Link(square, 0, g.Graph.OutputNode, 0);
            return RenderGraphBlocks(g.Graph, blockCount).Left;
        };
        auto loudest = [](const std::vector<float>& x, size_t from, size_t to)
        {
            float peak = 0.0f;
            for (size_t i = from; i < std::min(to, x.size()); ++i)
                peak = std::max(peak, std::fabs(x[i]));
            return peak;
        };
        {
            const std::vector<float> counted = gatedByCount("0 0.1 C3; 1.5 0.2 E3", 1, 0.5f, blocks);
            CHECK(loudest(counted, B, beat / 10) > 0.5f);                  // C counted while it plays
            CHECK(loudest(counted, beat * 3 / 4, beat * 3 / 2 - B) == 0.0f); // freed once it rang out (40 ms release, 4 quiet blocks)
            CHECK(loudest(counted, beat * 3 / 2 + B, beat * 3 / 2 + 2 * B) > 0.5f); // E counted
            CHECK(loudest(gatedByCount("0 1 C3; 0 1 E3; 0 1 G3", 2, 1.5f, blocks), B, beat) > 0.5f);  // 2 voices sound
            CHECK(loudest(gatedByCount("0 1 C3; 0 1 E3; 0 1 G3", 2, 2.5f, blocks), 0, blocks * B) == 0.0f); // never 3
            // A graph that never finishes by itself (Glass Bell: its reverb rings on): freed after four silent blocks.
            const uint32_t long8 = static_cast<uint32_t>(8.0f * rate / B);
            const std::vector<float> bell = gatedByCount("0 0.1 A4", 8, 0.5f, long8, "Glass Bell");
            CHECK(loudest(bell, B, 2 * B) > 0.5f && loudest(bell, long8 * B - 4 * B, long8 * B) == 0.0f);
        }

        // 10. Mono: one voice; E starts its own attack while C (held) fades out. Legato: E glides C's voice (no new attack): the
        //     sound never drops, and it ends with E's Note Off.
        {
            const std::vector<float> mono = RenderClip("Square Lead", "0 1 C4; 0.5 1 E4", 8, VoiceMode::Mono, blocks);
            const std::vector<float> c = RenderClip("Square Lead", "0 1 C4", 8, VoiceMode::Poly, blocks);
            const std::vector<float> e = RenderClip("Square Lead", "0.5 1 E4", 8, VoiceMode::Poly, blocks);
            const size_t steal = beat / 2;
            std::vector<float> expected = e;
            for (size_t i = 0; i < c.size(); ++i)
                expected[i] += c[i] * (i < steal ? 1.0f : (i - steal < fade ? 1.0f - static_cast<float>(i - steal + 1) / static_cast<float>(fade) : 0.0f));
            CHECK(MaxDifference(mono, expected) < 2e-5f);

            const std::vector<float> legato = RenderClip("Square Lead", "0 1 C4; 0.5 1 E4", 8, VoiceMode::Legato, blocks);
            CHECK(MaxDifference(legato, c, 0, steal - steal % B) < 1e-6f); // C as alone up to the block E starts in
            // The envelope goes on: right after E's start the level is the held level (Mono's new attack starts from 0).
            auto rms = [](const std::vector<float>& x, size_t from, size_t count)
            {
                double sum = 0.0;
                for (size_t i = from; i < from + count && i < x.size(); ++i)
                    sum += static_cast<double>(x[i]) * x[i];
                return static_cast<float>(std::sqrt(sum / static_cast<double>(count)));
            };
            const float held = rms(legato, steal - 2048, 2048);
            const float after = rms(legato, steal + 256, 256);
            CHECK(held > 0.01f && std::fabs(after - held) < 0.25f * held);
            CHECK(rms(e, steal, 64) < 0.5f * held); // (a new attack does start low: the check above means something)
            // Pitch after the glide: E4 (329.63 Hz), from the square's rising zero crossings over 0.2 s.
            const size_t from = steal + 2048, count = static_cast<size_t>(0.2f * rate);
            int crossings = 0;
            for (size_t i = from + 1; i < from + count; ++i)
                crossings += legato[i - 1] <= 0.0f && legato[i] > 0.0f;
            CHECK(std::fabs(crossings / 0.2f - 329.63f) < 10.0f);
            // It ends with E's Note Off (1.5 beats), not C's (1 beat): still loud between them.
            CHECK(rms(legato, beat + 4096, 2048) > 0.5f * held);
        }

        // 11. RenderSong: the same limits offline. A 3-note chord on 2 voices steals one; Mono plays one voice per note (each
        //     takes over the last); Legato one voice per phrase.
        {
            MusicRenderResult result;
            const std::vector<float> two = RenderSongLeft(OneTrackSong("Triangle Bass", { { 0.0, 1.0, 48, 0.8f }, { 0.0, 1.0, 52, 0.8f }, { 0.5, 1.0, 55, 0.8f } }, 2), &result);
            CHECK(result.Voices == 3 && result.StolenVoices == 1);
            const std::vector<float> cg = RenderSongLeft(OneTrackSong("Triangle Bass", { { 0.0, 1.0, 48, 0.8f }, { 0.5, 1.0, 55, 0.8f } }));
            const std::vector<float> e = RenderSongLeft(OneTrackSong("Triangle Bass", { { 0.0, 1.0, 52, 0.8f } }));
            const size_t steal = beat / 2;
            std::vector<float> expected = cg;
            for (size_t i = 0; i < std::min(e.size(), expected.size()); ++i)
                expected[i] += e[i] * (i < steal ? 1.0f : (i - steal < fade ? 1.0f - static_cast<float>(i - steal + 1) / static_cast<float>(fade) : 0.0f));
            CHECK(two.size() == expected.size() && MaxDifference(two, expected) < 2e-5f);
            CHECK(MaxStep(two, steal - 8, steal + fade + 8) < 2.0f * std::max(MaxStep(cg), MaxStep(e)) + 0.01f);

            RenderSongLeft(OneTrackSong("Square Lead", { { 0.0, 1.0, 60, 0.8f }, { 0.5, 1.0, 64, 0.8f }, { 2.0, 1.0, 67, 0.8f } }, 8, VoiceMode::Mono), &result);
            CHECK(result.Voices == 3 && result.StolenVoices == 1);
            const std::vector<float> legato = RenderSongLeft(OneTrackSong("Square Lead", { { 0.0, 1.0, 60, 0.8f }, { 0.5, 1.0, 64, 0.8f }, { 2.0, 1.0, 67, 0.8f } }, 8, VoiceMode::Legato), &result);
            CHECK(result.Voices == 2 && result.StolenVoices == 0);
            const std::vector<float> c = RenderSongLeft(OneTrackSong("Square Lead", { { 0.0, 1.0, 60, 0.8f } }));
            CHECK(MaxDifference(legato, c, 0, steal - steal % B) < 1e-6f);
        }

        // 12. The Note Clip's single-voice outputs drive a Flute node exactly as the Flute's own pins would (the graphs before
        //     the Notes wire keep working): Frequency, Velocity, Note On at the note's frame, Note Off at its end.
        {
            const uint32_t flutes = static_cast<uint32_t>(beat * 2 / B + 8);
            MixerTestGraph a;
            const uint32_t clip = a.Add("Note Clip", { { "Note List", std::string("0.5 1 A4 0.7") } });
            const uint32_t flute = a.Add("Flute", { { "Seed", int32_t(5) } });
            a.Link(clip, 1, flute, 0); // Frequency
            a.Link(clip, 2, flute, 1); // Note On
            a.Link(clip, 3, flute, 2); // Note Off
            a.Link(clip, 4, flute, 3); // Velocity
            a.Link(flute, 0, a.Graph.OutputNode, 0);
            MixerTestGraph b;
            const uint32_t flute2 = b.Add("Flute", { { "Seed", int32_t(5) }, { "Frequency", 440.0f }, { "Velocity", 0.7f } });
            GraphParameter on, off;
            on.Name = "On";
            on.IsTrigger = true;
            off.Name = "Off";
            off.IsTrigger = true;
            b.Graph.Parameters = { on, off };
            const uint32_t getOn = b.Add("Get Trigger", { { kParameterReferenceProperty, std::string("On") } });
            const uint32_t getOff = b.Add("Get Trigger", { { kParameterReferenceProperty, std::string("Off") } });
            b.Link(getOn, 0, flute2, 1);
            b.Link(getOff, 0, flute2, 2);
            b.Link(flute2, 0, b.Graph.OutputNode, 0);
            const std::vector<float> fromClip = RenderGraphBlocks(a.Graph, flutes).Left;
            const size_t onFrame = beat / 2, offFrame = beat * 3 / 2;
            const std::vector<float> direct = RenderGraphBlocks(b.Graph, flutes, [&](uint32_t block, AudioGraphInstance& instance, const AudioGraphProgram& program)
            {
                const size_t at = block * B;
                if (onFrame >= at && onFrame < at + B)
                    instance.FireParameter(program.FindParameter("On"), static_cast<uint32_t>(onFrame - at));
                if (offFrame >= at && offFrame < at + B)
                    instance.FireParameter(program.FindParameter("Off"), static_cast<uint32_t>(offFrame - at));
            }).Left;
            CHECK(!fromClip.empty() && SameBits(fromClip, direct));
        }

        // 12b. Instrument = Graph: a .naudiograph asset with the instrument parameters plays as the built-in one does; a graph not
        //      loaded yet is asked for (Build's missing list); a graph whose Instrument node plays that graph stays silent (no
        //      endless voices).
        {
            const AudioGraphId squareId = 0x5A11AD0001ull, loopId = 0x5A11AD0002ull, absentId = 0x5A11AD0003ull;
            Ref<NodeGraphAsset> square = CreateRef<NodeGraphAsset>();
            MakeBuiltInInstrument("Square Lead", square->Graph);
            square->Recompile();
            AudioGraphRegistry::Register(squareId, square);
            auto graphClip = [&](uint64_t handle, std::vector<AssetHandle>* missing = nullptr)
            {
                MixerTestGraph g;
                const uint32_t clip = g.Add("Note Clip", { { "Note List", std::string("0 1 C4; 0 1 E4") } });
                const uint32_t player = g.Add("Instrument", { { "Instrument", InstrumentChoice("Graph") }, { "Graph", handle } });
                g.Link(clip, 0, player, 0);
                g.Link(player, 0, g.Graph.OutputNode, 0);
                if (missing)
                {
                    std::string error;
                    CHECK(AudioGraphProgram::Build(g.Graph, *missing, error) == nullptr && !error.empty());
                    return std::vector<float>();
                }
                return RenderGraphBlocks(g.Graph, blocks).Left;
            };
            CHECK(MaxDifference(graphClip(squareId), RenderClip("Square Lead", "0 1 C4; 0 1 E4", 8, VoiceMode::Poly, blocks)) < 1e-6f);
            std::vector<AssetHandle> missing;
            graphClip(absentId, &missing);
            CHECK(missing.size() == 1 && missing[0] == AssetHandle(absentId));

            Ref<NodeGraphAsset> loop = CreateRef<NodeGraphAsset>();
            {
                MixerTestGraph g;
                const uint32_t clip = g.Add("Note Clip", { { "Note List", std::string("0 1 C4") } });
                const uint32_t player = g.Add("Instrument", { { "Instrument", InstrumentChoice("Graph") }, { "Graph", uint64_t(loopId) } });
                g.Link(clip, 0, player, 0);
                g.Link(player, 0, g.Graph.OutputNode, 0);
                loop->Graph = g.Graph;
            }
            loop->Recompile();
            AudioGraphRegistry::Register(loopId, loop);
            // (one warning, however many voices the clip starts: the nested voices are never made)
            std::vector<std::string> logs;
            SetLogCallback([&](LogLevel level, std::string_view message) { if (level == LogLevel::Warn) logs.emplace_back(message); });
            const std::vector<float> looped = graphClip(loopId);
            SetLogCallback(nullptr);
            CHECK(looped.size() == blocks * B && loudest(looped, 0, looped.size()) == 0.0f);
            CHECK(logs.size() == 1 && logs[0].find("inside itself") != std::string::npos);
            AudioGraphRegistry::Unregister(squareId);
            AudioGraphRegistry::Unregister(loopId);
        }

        // 12c. A Note List with a mistake: one warning naming the note, and the notes before it play (as ParseNoteClipText keeps).
        {
            std::vector<std::string> logs;
            SetLogCallback([&](LogLevel level, std::string_view message) { if (level == LogLevel::Warn) logs.emplace_back(message); });
            const std::vector<float> wrong = RenderClip("Square Lead", "0 1 C4; 1 1 H4; 2 1 E4", 8, VoiceMode::Poly, blocks);
            SetLogCallback(nullptr);
            CHECK(logs.size() == 1 && logs[0].find("Note List") != std::string::npos && logs[0].find("H4") != std::string::npos);
            CHECK(MaxDifference(wrong, RenderClip("Square Lead", "0 1 C4", 8, VoiceMode::Poly, blocks)) == 0.0f);
        }

        // 13. Note Clip timing and Loop: a looping clip plays its notes again every Length beats (one bar here), at the frame.
        {
            MixerTestGraph g;
            const uint32_t clip = g.Add("Note Clip", { { "Note List", std::string("0 0.5 C4; 2 0.5 E4") }, { "Loop", true }, { "Tempo", 240.0f } });
            const uint32_t player = g.Add("Instrument", { { "Instrument", InstrumentChoice("Square Lead") } });
            g.Link(clip, 0, player, 0);
            g.Link(player, 0, g.Graph.OutputNode, 0);
            const size_t bar = static_cast<size_t>(rate); // 4 beats at 240 BPM
            const std::vector<float> looped = RenderGraphBlocks(g.Graph, static_cast<uint32_t>(2 * bar / B + 8)).Left;
            const std::vector<float> once = RenderClip("Square Lead", "0 0.25 C4; 1 0.25 E4", 8, VoiceMode::Poly, static_cast<uint32_t>(2 * bar / B + 8));
            // (240 BPM: the looped clip's beats are half as long; its first bar is the 120 BPM clip's first two beats)
            CHECK(MaxDifference(looped, once, 0, bar - bar % B) < 1e-5f);
            float second = 0.0f;
            for (size_t i = bar; i < bar + 4096; ++i)
                second = std::max(second, std::fabs(looped[i]));
            CHECK(second > 0.05f); // the second pass sounds
        }
    }
