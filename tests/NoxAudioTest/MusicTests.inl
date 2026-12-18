// Music tests (NoxAudio/Music.h, the Flute node). Included by main.cpp inside its anonymous namespace: uses CHECK.

    // Pitch of a stretch of samples: the first autocorrelation peak above 85 % of the largest (no octave errors), refined
    // by a parabola through its neighbours.
    float MeasurePitch(const std::vector<float>& samples, float rate, size_t from, size_t length)
    {
        const size_t minLag = static_cast<size_t>(rate / 3000.0f), maxLag = static_cast<size_t>(rate / 50.0f);
        if (from + length + maxLag + 2 > samples.size())
            return 0.0f;
        std::vector<double> r(maxLag + 2, 0.0);
        for (size_t lag = minLag; lag <= maxLag + 1; ++lag)
            for (size_t i = 0; i < length; ++i)
                r[lag] += static_cast<double>(samples[from + i]) * samples[from + i + lag];
        double best = 0.0;
        for (size_t lag = minLag; lag <= maxLag; ++lag)
            best = std::max(best, r[lag]);
        size_t lag = 0;
        for (size_t l = minLag + 1; l <= maxLag && !lag; ++l)
            if (r[l] > 0.85 * best && r[l] >= r[l - 1] && r[l] >= r[l + 1])
                lag = l;
        if (!lag)
            return 0.0f;
        const double a = r[lag - 1], b = r[lag], c = r[lag + 1];
        const double shift = 0.5 * (a - c) / (a - 2.0 * b + c);
        return static_cast<float>(rate / (lag + shift));
    }

    // One note on one instrument, tempo 60 (a beat is a second); the left channel.
    std::vector<float> RenderOneNote(const std::string& instrument, int key, double startBeats, double lengthBeats, float rate, uint32_t* outFrames = nullptr)
    {
        MusicSong song;
        song.Tempo = 60.0;
        MusicTrack track;
        track.Instrument = instrument;
        track.Notes.push_back({ startBeats, lengthBeats, key, 0.8f });
        song.Tracks.push_back(track);
        MusicRenderSettings settings;
        settings.SampleRate = rate;
        MusicRenderResult result;
        std::string error;
        if (!RenderSong(song, settings, result, error))
        {
            std::cerr << "  RenderSong: " << error << "\n";
            return {};
        }
        if (outFrames)
            *outFrames = result.Frames;
        std::vector<float> left(result.Frames);
        for (uint32_t i = 0; i < result.Frames; ++i)
            left[i] = result.Interleaved[i * 2];
        return left;
    }

    // Pitch of a plain wave (one rising zero crossing a period): crossings counted between `from` and `to`, interpolated.
    float MeasureCrossings(const std::vector<float>& samples, float rate, size_t from, size_t to)
    {
        double first = -1.0, last = -1.0;
        int periods = 0;
        for (size_t i = from + 1; i < std::min(to, samples.size()); ++i)
            if (samples[i - 1] < 0.0f && samples[i] >= 0.0f)
            {
                const double t = (i - 1) + (-samples[i - 1]) / (samples[i] - samples[i - 1]);
                if (first < 0.0)
                    first = t;
                else
                    ++periods;
                last = t;
            }
        return periods > 0 ? static_cast<float>(periods / ((last - first) / rate)) : 0.0f;
    }

    float Cents(float measured, float wanted) { return measured > 0.0f ? 1200.0f * std::log2(measured / wanted) : 9999.0f; }

    void TestMusic()
    {
        std::cout << "[Test] Music: instruments, Flute pitch, note timing, test songs, MIDI round trip...\n";
        RegisterAudioGraphNodeTypes();
        const float rate = 48000.0f;

        // 1. Every built-in instrument builds, sounds, stays finite and ends (Output's On Finished or silence).
        for (const std::string& name : BuiltInInstrumentNames())
        {
            uint32_t frames = 0;
            const std::vector<float> x = RenderOneNote(name, name.rfind("Chip", 0) == 0 ? 45 : 69, 0.0, 0.5, rate, &frames);
            float peak = 0.0f;
            bool finite = !x.empty();
            for (float v : x)
            {
                finite = finite && std::isfinite(v);
                peak = std::max(peak, std::fabs(v));
            }
            CHECK(finite);
            CHECK(peak > 0.01f && peak < 1.0f);
            CHECK(frames < static_cast<uint32_t>((0.5f + 4.0f + 0.3f) * rate));
            if (!finite || peak <= 0.01f || peak >= 1.0f)
                std::cerr << "  instrument " << name << ": peak " << peak << "\n";
        }

        // 2. Pitch: the Flute (STK's model, corrected) within 5 cents over its range; the chip voices exactly.
        for (int key : { 60, 69, 74, 81, 86, 93 })
        {
            const float wanted = 440.0f * std::exp2((key - 69) / 12.0f);
            const float cents = Cents(MeasurePitch(RenderOneNote("Flute", key, 0.0, 1.0, rate), rate, static_cast<size_t>(0.3f * rate), 4096), wanted);
            CHECK(std::fabs(cents) < 5.0f);
            if (std::fabs(cents) >= 5.0f)
                std::cerr << "  Flute key " << key << ": " << cents << " cents\n";
        }
        for (const char* name : { "Square Lead", "Pulse 25", "Triangle Bass" })
        {
            const float cents = Cents(MeasureCrossings(RenderOneNote(name, 57, 0.0, 2.0, rate), rate, static_cast<size_t>(0.2f * rate),
                                                       static_cast<size_t>(1.8f * rate)), 220.0f);
            CHECK(std::fabs(cents) < 0.1f);
            if (std::fabs(cents) >= 0.1f)
                std::cerr << "  " << name << " A3: " << cents << " cents\n";
        }

        // 3. Timing: a note at beat 0.5 (tempo 60) starts at sample 24000, not at a block edge.
        {
            const std::vector<float> x = RenderOneNote("Triangle Bass", 57, 0.5, 0.5, rate);
            size_t first = 0;
            while (first < x.size() && std::fabs(x[first]) < 1.0e-7f)
                ++first;
            CHECK(first >= 24000 && first <= 24004);
        }

        // 3b. FireParameter(index, frame): a trigger parameter fires at that frame of the next block (Note Off lands on its sample).
        {
            NodeGraph graph = CreateEmptyAudioGraph();
            GraphParameter parameter;
            parameter.Name = "Go";
            parameter.DefaultValue = 0.0f;
            parameter.IsTrigger = true;
            graph.Parameters.push_back(parameter);
            GraphNode get;
            get.Id = graph.NextNodeId++;
            get.TypeName = "Get Trigger";
            get.Properties[kParameterReferenceProperty] = std::string("Go");
            GraphNode envelope;
            envelope.Id = graph.NextNodeId++;
            envelope.TypeName = "AD Envelope";
            envelope.Properties["Attack"] = 0.001f;
            graph.Nodes.push_back(get);
            graph.Nodes.push_back(envelope);
            graph.Links.push_back({ get.Id, 0, envelope.Id, 0, {} });
            graph.Links.push_back({ envelope.Id, 0, graph.OutputNode, 0, {} });
            std::vector<AssetHandle> missing;
            std::string error;
            auto program = AudioGraphProgram::Build(graph, missing, error);
            CHECK(program != nullptr);
            if (program)
            {
                AudioGraphInstance instance(program, rate, 1, nullptr);
                instance.FireParameter(program->FindParameter("Go"), 100);
                instance.Process();
                uint32_t first = 0;
                while (first < kAudioGraphBlockFrames && instance.Left()[first] == 0.0f)
                    ++first;
                CHECK(first >= 100 && first <= 101);
            }
        }

        // 4. The test songs render: every note a voice, no clipping, the expected length.
        for (const std::string& name : DemoSongNames())
        {
            MusicSong song;
            CHECK(MakeDemoSong(name, song));
            size_t notes = 0;
            for (const MusicTrack& track : song.Tracks)
                notes += track.Notes.size();
            MusicRenderSettings settings;
            MusicRenderResult result;
            std::string error;
            CHECK(RenderSong(song, settings, result, error));
            CHECK(result.Voices == notes);
            CHECK(result.Peak > 0.1f && result.Peak <= 1.0f);
            CHECK(result.Warnings.empty());
            const double seconds = song.BeatsToSeconds(song.LengthBeats());
            CHECK(result.Frames > seconds * settings.SampleRate && result.Frames < (seconds + 5.0) * settings.SampleRate);
        }

        // 5. MIDI: export a test song, import it, get the same tracks and notes back (times within 2 ms).
        for (const std::string& name : DemoSongNames())
        {
            MusicSong song, back;
            MakeDemoSong(name, song);
            const std::filesystem::path path = std::filesystem::temp_directory_path() / "noxaudio_test_song.mid";
            std::string error;
            CHECK(ExportMidi(song, path, error));
            CHECK(ImportMidi(path, back, error));
            CHECK(std::fabs(back.Tempo - song.Tempo) < 0.01);
            CHECK(back.Tracks.size() == song.Tracks.size());
            for (size_t t = 0; t < std::min(back.Tracks.size(), song.Tracks.size()); ++t)
            {
                std::vector<MusicNote> a = song.Tracks[t].Notes, b = back.Tracks[t].Notes;
                CHECK(back.Tracks[t].Instrument == song.Tracks[t].Instrument);
                CHECK(back.Tracks[t].Drums == song.Tracks[t].Drums);
                CHECK(a.size() == b.size());
                auto order = [](const MusicNote& x, const MusicNote& y) { return x.Start != y.Start ? x.Start < y.Start : x.Key < y.Key; };
                std::sort(a.begin(), a.end(), order);
                std::sort(b.begin(), b.end(), order);
                const double tolerance = 0.002 * song.Tempo / 60.0; // 2 ms in beats
                bool same = a.size() == b.size();
                for (size_t i = 0; same && i < a.size(); ++i)
                    same = a[i].Key == b[i].Key && std::fabs(a[i].Start - b[i].Start) < tolerance && std::fabs(a[i].Length - b[i].Length) < tolerance &&
                           std::fabs(a[i].Velocity - b[i].Velocity) < 1.0f / 127.0f + 1.0e-4f;
                CHECK(same);
            }
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }

        // 8. Stems: each track rendered alone (OnlyTrack, UnityTrackMix) and mixed with its gain and pan gives the whole song,
        //    sample for sample (the voices keep their seeds, so the chip drums' noise is the same too).
        {
            MusicSong song;
            MakeDemoSong("Korobeiniki", song);
            MusicRenderSettings settings;
            MusicRenderResult whole;
            std::string error;
            CHECK(RenderSong(song, settings, whole, error));
            std::vector<float> sum(whole.Interleaved.size(), 0.0f);
            for (size_t t = 0; t < song.Tracks.size(); ++t)
            {
                MusicRenderSettings one = settings;
                one.OnlyTrack = static_cast<int32_t>(t);
                one.UnityTrackMix = true;
                MusicRenderResult stem;
                CHECK(RenderSong(song, one, stem, error));
                const float gain = std::pow(10.0f, song.Tracks[t].GainDb / 20.0f);
                const double angle = (song.Tracks[t].Pan + 1.0) * 3.14159265358979323846 / 4.0;
                const float left = gain * static_cast<float>(std::cos(angle) * std::sqrt(2.0));
                const float right = gain * static_cast<float>(std::sin(angle) * std::sqrt(2.0));
                for (size_t i = 0; i + 1 < stem.Interleaved.size() && i + 1 < sum.size(); i += 2)
                {
                    sum[i] += stem.Interleaved[i] * left;
                    sum[i + 1] += stem.Interleaved[i + 1] * right;
                }
            }
            float worst = 0.0f;
            for (size_t i = 0; i < sum.size(); ++i)
                worst = std::max(worst, std::fabs(sum[i] - whole.Interleaved[i]));
            CHECK(worst < 1.0e-5f);
        }
    }
