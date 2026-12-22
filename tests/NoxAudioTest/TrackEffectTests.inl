// An instrument's effects run once per track (RenderSong), the Bus Input node, pitched clips. Included by main.cpp inside its
// anonymous namespace: uses CHECK and the helpers of the tests before it.

    // Square Lead through effects at its end, which RenderSong takes off into the track's bus -- or not: with `perNote` a node beside
    // the chain also listens to each of them, so they have to stay in the voices.
    bool LeadWithEffects(NodeGraph& graph, bool perNote)
    {
        if (!MakeBuiltInInstrument("Square Lead", graph))
            return false;
        GraphLink left{}, right{};
        std::erase_if(graph.Links, [&](const GraphLink& link)
        {
            if (link.ToNode != graph.OutputNode)
                return false;
            if (link.ToPin <= 1) // (and On Finished goes: it would cut the echoes off in the voices, but not in the bus)
                (link.ToPin == 0 ? left : right) = link;
            return true;
        });
        for (const char* type : { "EQ", "Delay", "Filter" })
        {
            GraphNode node;
            node.Id = graph.NextNodeId++;
            node.TypeName = type;
            if (std::string(type) == "Filter")
                node.Properties["Frequency"] = 3000.0f;
            if (std::string(type) == "Delay") // (short: a voice that is quiet between two echoes ends, and loses those that follow)
                node.Properties["Time Left"] = node.Properties["Time Right"] = 40.0f;
            const uint32_t id = node.Id;
            graph.Nodes.push_back(node);
            graph.Links.push_back({ left.FromNode, left.FromPin, id, 0 });
            graph.Links.push_back({ right.FromNode, right.FromPin, id, 1 });
            left = { id, 0, 0, 0 };
            right = { id, 1, 0, 0 };
            if (perNote)
            {
                GraphNode listener;
                listener.Id = graph.NextNodeId++;
                listener.TypeName = "Stereo To Mono";
                graph.Links.push_back({ id, 0, listener.Id, 0 });
                graph.Nodes.push_back(listener);
            }
        }
        graph.Links.push_back({ left.FromNode, left.FromPin, graph.OutputNode, 0 });
        graph.Links.push_back({ right.FromNode, right.FromPin, graph.OutputNode, 1 });
        return true;
    }

    MusicRenderSettings WithLead(bool perNote)
    {
        MusicRenderSettings settings;
        settings.MaxTailSeconds = 12.0f; // (the echoes die away in both)
        settings.ResolveInstrument = [perNote](const std::string& name, NodeGraph& graph) { return name == "Lead FX" && LeadWithEffects(graph, perNote); };
        return settings;
    }

    double Seconds(const std::function<void()>& work)
    {
        const auto start = std::chrono::steady_clock::now();
        work();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    void TestTrackEffects()
    {
        std::cout << "[Test] Effects once per track, Bus Input, pitched clips...\n";
        std::string error;

        // 1. The same sound as with the effects in every note.
        {
            MusicSong song = OneTrackSong("Lead FX", { { 0.0, 1.0, 60, 0.8f }, { 0.5, 1.0, 64, 0.7f }, { 1.0, 2.0, 67, 0.9f }, { 3.0, 0.5, 72, 0.6f } });
            song.Tracks[0].Pan = 0.4f;
            song.Tracks[0].GainDb = -5.0f;
            MusicRenderResult shared, perNote;
            const double fast = Seconds([&]() { CHECK(RenderSong(song, WithLead(false), shared, error)); });
            const double slow = Seconds([&]() { CHECK(RenderSong(song, WithLead(true), perNote, error)); });
            const float residual = ResidualDb(shared.Interleaved, perNote.Interleaved);
            std::cout << "  EQ, Delay, Filter once per track against once per note: " << residual << " dB difference; " << slow / fast << " times faster\n";
            CHECK(shared.Peak > 0.05f);
            CHECK(residual < -55.0f); // (a voice ends when it is quiet, with its last echoes; the bus lets them ring out)

            // One track rendered alone is the same as in the song (a studio's stems).
            song.Tracks.push_back(song.Tracks[0]);
            song.Tracks[1].Instrument = "Square Lead";
            MusicRenderResult whole, first, second;
            MusicRenderSettings one = WithLead(false);
            CHECK(RenderSong(song, one, whole, error));
            one.OnlyTrack = 0;
            CHECK(RenderSong(song, one, first, error));
            one.OnlyTrack = 1;
            CHECK(RenderSong(song, one, second, error));
            std::vector<float> sum(whole.Interleaved.size(), 0.0f);
            for (const MusicRenderResult* part : { &first, &second })
                for (size_t i = 0; i < std::min(sum.size(), part->Interleaved.size()); ++i)
                    sum[i] += part->Interleaved[i];
            CHECK(ResidualDb(sum, whole.Interleaved) < -100.0f);
        }

        // 2. In a finished song: layers, sends, a duck, swing, a loop whose echoes run into its start.
        {
            const char* text = R"(Song: Bus
Tempo: 120
Swing: 0.4
Loop: true
Length: 8
Loudness: -18
Patterns:
  tune: "A4:1 C5:.5 D5 E5:2 | A4:1 C5:.5 D5 E5:2 |"
  low: "A3:4 | E3:4 |"
  beat: { Grid: 0.25, kick: "x... x... x... x..." }
Tracks:
  - { Name: Lead, Instrument: Square Lead, Volume: -6, Pan: -0.3, Reverb: -10, Delay: -14, Duck: { By: Drums, Drum: kick, Amount: 6 }, Play: tune }
  - { Name: Combat, Instrument: Square Lead, Volume: -9, Layer: combat, Play: low }
  - { Name: Drums, Instrument: Studio Kit, Play: beat* }
)";
            MusicSong song;
            CHECK(ParseSong(text, song, error));
            CHECK(song.Tracks.size() == 3);
            for (size_t t = 0; t < 2 && t < song.Tracks.size(); ++t)
                song.Tracks[t].Instrument = "Lead FX";
            MusicRenderResult shared, perNote;
            CHECK(RenderSong(song, WithLead(false), shared, error) && RenderSong(song, WithLead(true), perNote, error));
            if (!error.empty())
                std::cerr << "  " << error << "\n";
            CHECK(shared.Stems.size() == 2);
            std::vector<float> sum(shared.Interleaved.size(), 0.0f);
            for (const MusicRenderResult::Stem& stem : shared.Stems)
                for (size_t i = 0; i < std::min(sum.size(), stem.Interleaved.size()); ++i)
                    sum[i] += stem.Interleaved[i];
            const AudioMeasurement measured = MeasureAudio(shared.Interleaved, 2, 48000);
            const float residual = ResidualDb(shared.Interleaved, perNote.Interleaved), stems = ResidualDb(sum, shared.Interleaved);
            std::cout << "  a loop with layers, sends and a duck: " << residual << " dB difference, stems against the mix " << stems << " dB, loop seam " << measured.LoopSeam << "\n";
            CHECK(residual < -50.0f);
            CHECK(stems < -100.0f);
            CHECK(measured.LoopSeam <= 1.0f);
            CHECK(shared.Frames == 4u * 48000u);
        }

        // 3. A voice taken over on its very first frame is not heard.
        {
            MusicRenderResult both, last;
            CHECK(RenderSong(OneTrackSong("Square Lead", { { 0.0, 1.0, 60, 0.8f }, { 0.0, 1.0, 72, 0.8f } }, 1), {}, both, error));
            CHECK(both.StolenVoices == 1);
            const float pitch = MeasurePitch(std::vector<float>(both.Interleaved.begin(), both.Interleaved.end()), 96000.0f, 0, 4096);
            CHECK(pitch > 0.0f);
        }

        // 4. Bus Input: gives what was set, silence without.
        {
            MixerTestGraph g;
            const uint32_t bus = g.Add("Bus Input");
            g.Link(bus, 0, g.Graph.OutputNode, 0);
            g.Link(bus, 1, g.Graph.OutputNode, 1);
            std::vector<float> left(kAudioGraphBlockFrames), right(kAudioGraphBlockFrames);
            for (uint32_t i = 0; i < kAudioGraphBlockFrames; ++i)
            {
                left[i] = static_cast<float>(i) / 1000.0f;
                right[i] = -left[i];
            }
            const Rendered out = RenderGraphBlocks(g.Graph, 3, [&](uint32_t block, AudioGraphInstance& instance, const AudioGraphProgram&)
                { instance.SetBusInput(block == 1 ? left.data() : nullptr, block == 1 ? right.data() : nullptr); });
            const size_t B = kAudioGraphBlockFrames;
            CHECK(out.Built && out.Left.size() == 3 * B);
            float outside = 0.0f, wrong = 0.0f;
            for (size_t i = 0; i < out.Left.size(); ++i)
            {
                if (i / B == 1)
                    wrong = std::max({ wrong, std::fabs(out.Left[i] - left[i - B]), std::fabs(out.Right[i] - right[i - B]) });
                else
                    outside = std::max({ outside, std::fabs(out.Left[i]), std::fabs(out.Right[i]) });
            }
            CHECK(wrong < 1.0e-6f && outside == 0.0f);
        }

        // 5. Clips at another pitch: the right note, little that is not the note, no step where they loop. Two octaves up to three down.
        {
            const auto sine = [](float hertz, uint32_t rate, uint32_t frames)
            {
                std::vector<float> samples(frames);
                for (uint32_t i = 0; i < frames; ++i)
                    samples[i] = 0.5f * static_cast<float>(std::sin(2.0 * 3.14159265358979 * hertz * i / rate));
                return AudioClip::CreateFromSamples(std::move(samples), rate, 1, "sine");
            };
            const auto play = [&](const Ref<AudioClip>& clip, float semitones, uint32_t blocks)
            {
                AudioClipRegistry::Register(AudioClipId(4711), clip);
                MixerTestGraph g;
                const uint32_t start = g.Add("On Play");
                const uint32_t player = g.Add("Wave Player", { { "Clip", uint64_t(4711) }, { "Pitch Shift", semitones }, { "Loop", true } });
                g.Link(start, 0, player, 0);
                g.Link(player, 0, g.Graph.OutputNode, 0);
                g.Link(player, 1, g.Graph.OutputNode, 1);
                std::vector<float> out = RenderGraphBlocks(g.Graph, blocks).Left;
                AudioClipRegistry::Unregister(AudioClipId(4711));
                return out;
            };
            // What is left of a sine after taking its own frequency out (dB under it).
            const auto dirt = [](const std::vector<float>& x, double hertz)
            {
                double s = 0.0, c = 0.0, ss = 0.0, cc = 0.0, sc = 0.0;
                const size_t from = 480;
                const double w = 2.0 * 3.14159265358979 * hertz / 48000.0;
                for (size_t i = from; i < x.size(); ++i)
                {
                    const double a = std::sin(w * i), b = std::cos(w * i);
                    s += x[i] * a; c += x[i] * b; ss += a * a; cc += b * b; sc += a * b;
                }
                const double det = ss * cc - sc * sc, A = (s * cc - c * sc) / det, B = (c * ss - s * sc) / det;
                double rest = 0.0, tone = 1e-20;
                for (size_t i = from; i < x.size(); ++i)
                {
                    const double t = A * std::sin(w * i) + B * std::cos(w * i);
                    tone += t * t;
                    rest += (x[i] - t) * (x[i] - t);
                }
                return static_cast<float>(10.0 * std::log10(rest / tone + 1e-20));
            };
            const Ref<AudioClip> clip = sine(500.0f, 48000, 48000);
            for (const float semitones : { -36.0f, -12.0f, -5.0f, -0.3f, 0.0f, 0.3f, 7.0f, 12.0f, 24.0f })
            {
                const std::vector<float> out = play(clip, semitones, 750); // 4 s: round the loop at every pitch but the lowest
                const float left = dirt(out, 500.0 * std::pow(2.0, semitones / 12.0));
                std::cout << "  a clip " << semitones << " semitones: " << left << " dB beside the note\n";
                CHECK(!out.empty() && left < -50.0f);
            }

            // A clip whose rate is only not the mixer's keeps its highs, and a vibrato around its own pitch changes nothing but the pitch.
            const auto level = [](const std::vector<float>& x)
            {
                double sum = 0.0;
                for (size_t i = 480; i < x.size(); ++i)
                    sum += x[i] * x[i];
                return static_cast<float>(10.0 * std::log10(2.0 * sum / static_cast<double>(x.size() - 480) + 1e-20));
            };
            const float plain = level(play(sine(8000.0f, 44100, 44100), 0.0f, 300));
            const float down = level(play(sine(8000.0f, 48000, 48000), -0.05f, 300)), up = level(play(sine(8000.0f, 48000, 48000), 0.05f, 300));
            std::cout << "  8 kHz of a 44.1 kHz clip at 48 kHz: " << plain + 6.0206f << " dB; 0.05 semitones down / up: " << down + 6.0206f << " / " << up + 6.0206f << " dB\n";
            CHECK(std::fabs(plain + 6.0206f) < 1.5f);
            CHECK(std::fabs(down - up) < 0.5f);
        }
    }
