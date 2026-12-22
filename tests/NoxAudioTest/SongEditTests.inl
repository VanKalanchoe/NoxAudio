// Songs changed by an editor (Nox Studio): every field through the text and back, the author's text kept, the render in steps, the
// instrument list, Auto-Pan and Bypass.

namespace
{
    const char* const kEditSong = R"(# Night music. Written by hand.
# Second line.
Song: Edit
Tempo: 100      # quick
Meter: 4
Humanize: { Time: 8, Velocity: 0.1, Seed: 3 }
Loop: true
Loudness: -18
Reverb: { Decay Time: 2.2 }

# The harmony
Chords: { verse: "Am:4 F C G/B" }
Patterns:
  tune: "A4:2 C5:1 D | E:2 - | [C5 E]:2 ~ | A4:4"
  arp: { Chords: verse, Steps: "1 2 3 1'", Length: 0.5, Low: C4 }
  beat: { Grid: 0.25, kick: "x... x... x... x...", hat: "x.x. x.x. x.x. x.x." }
Tracks:
  # sings
  - { Name: Lead, Instrument: Soft Lead, Volume: -4, Pan: 0.1, Reverb: -12, Play: "tune tune!0.8" }
  - { Name: Arp, Instrument: Harp, Volume: -8, Play: "arp*2" }
  # drives
  - { Name: Drums, Instrument: Studio Kit, Play: "beat*", Layer: combat }
  - Name: Bass
    Instrument: Synth Bass
    Duck: { By: Drums, Drum: kick, Amount: 5, Beats: 0.5 }
    Fade: "0:-20 16:0"
    Effects:
      - Chorus: { Rate: 0.6 }
    Notes: |
      0 4 A2 0.8
      4 4 F2 0.8
)";

    NoxAudio::MusicSong RandomSong(uint32_t seed)
    {
        std::mt19937 random(seed);
        auto real = [&](float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); };
        auto whole = [&](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
        NoxAudio::MusicSong song;
        song.Name = "R" + std::to_string(seed) + ": \"quoted\" # \xC3\xA4";
        song.Tempo = real(60, 180);
        song.BeatsPerBar = whole(3, 5);
        song.Swing = whole(0, 1) ? real(0, 1) : 0.0f;
        song.SwingGrid = whole(0, 1) ? 0.5 : 0.25;
        song.HumanizeMs = whole(0, 1) ? real(1, 20) : 0.0f;
        song.HumanizeSeed = song.HumanizeMs > 0.0f ? whole(1, 99) : 1;
        song.Loop = whole(0, 1);
        song.LoopBeats = 4.0 * whole(1, 3) * song.BeatsPerBar;
        song.LoudnessLufs = whole(0, 1) ? real(-24, -14) : 0.0f;
        song.CeilingDb = real(-3, -0.5f);
        song.VolumeDb = real(-6, 6);
        song.SoftLimit = song.LoudnessLufs == 0.0f;
        song.Reverb = { { "Decay Time", real(0.5f, 4) }, { "Room Size", real(0, 1) } };
        song.Delay = { { "Beats", 0.75f }, { "Mode", 1.0f } };
        song.Master = { { NoxAudio::AudioEffectType::Compressor, { { "Threshold", real(-30, -10) } } } };
        song.Studio = { { "Export", "flac" } };
        const std::vector<NoxAudio::InstrumentInfo>& list = NoxAudio::InstrumentList();
        for (int t = whole(1, 4); t > 0; --t)
        {
            NoxAudio::MusicTrack track;
            const NoxAudio::InstrumentInfo& info = list[static_cast<size_t>(whole(0, static_cast<int>(list.size()) - 1))];
            track.Name = "T" + std::to_string(t);
            track.Instrument = info.Name == NoxAudio::kSampler ? "Harp" : info.Name;
            track.Drums = info.Drums;
            if (info.Name != NoxAudio::kSampler)
                for (const NoxAudio::InstrumentDial& dial : info.Dials)
                    if (whole(0, 3) == 0)
                        track.Dials.emplace_back(dial.Short, real(dial.Min, dial.Max));
            track.GainDb = real(-20, 6);
            track.Pan = real(-1, 1);
            track.Mute = whole(0, 5) == 0;
            track.Voices = whole(1, 20);
            track.Mode = static_cast<NoxAudio::VoiceMode>(whole(0, 2));
            track.ReverbSendDb = whole(0, 1) ? real(-30, 0) : track.ReverbSendDb;
            track.DelaySendDb = whole(0, 1) ? real(-30, 0) : track.DelaySendDb;
            track.Fade = { { 0.0, real(-20, 0) }, { 3.5, 0.0f } };
            track.Effects = { { NoxAudio::AudioEffectType::AutoPan, { { "Depth", real(0, 1) } }, whole(0, 1) == 1 }, { NoxAudio::AudioEffectType::EQ, { { "Low Gain", real(-9, 9) } } } };
            if (!song.Tracks.empty())
            {
                track.DuckBy = song.Tracks.front().Name;
                track.DuckKey = whole(0, 1) ? 36 : 61; // (one with a drum's name, one without)
                track.DuckDb = real(1, 9);
            }
            for (int n = whole(0, 12); n > 0; --n)
                track.Notes.push_back({ real(0, 8), real(0.05f, 2), whole(30, 90), real(0.1f, 1) });
            std::stable_sort(track.Notes.begin(), track.Notes.end(), [](const auto& a, const auto& b) { return a.Start < b.Start; });
            song.Tracks.push_back(std::move(track));
        }
        return song;
    }
}

void TestSongEdits()
{
    using namespace NoxAudio;
    std::cout << "\n--- Songs changed by an editor ---\n";
    std::string error;

    // 1. The instrument list: every name once, dials with names of their own, every graph builds with its dials at both ends.
    std::set<std::string> names;
    for (const InstrumentInfo& info : InstrumentList())
    {
        CHECK(names.insert(info.Name).second);
        std::set<std::string> dials;
        for (const InstrumentDial& dial : info.Dials)
        {
            CHECK(dials.insert(dial.Short).second);
            CHECK(dial.Min < dial.Max && dial.Default >= dial.Min && dial.Default <= dial.Max);
        }
        if (info.Name == kChipDrumKit)
            continue;
        for (int end = 0; end < 3; ++end)
        {
            InstrumentDials values;
            for (const InstrumentDial& dial : info.Dials)
                if (end > 0)
                    values.emplace_back(dial.Short, end == 1 ? dial.Min : dial.Max);
            NodeGraph graph;
            CHECK(BuildInstrument(info.Name, values, {}, graph));
            std::vector<AssetHandle> missing;
            CHECK(AudioGraphProgram::Build(graph, missing, error) != nullptr);
        }
    }
    for (const std::string& name : BuiltInInstrumentNames())
        CHECK(FindInstrument(name) || name.rfind("Chip ", 0) == 0);

    // 2. Every field through the text and back, and the same sound.
    for (uint32_t seed = 1; seed <= 40; ++seed)
    {
        const MusicSong song = RandomSong(seed);
        const std::string text = SongText(song);
        MusicSong back;
        const bool parsed = ParseSong(text, back, error);
        CHECK(parsed);
        if (!parsed)
            std::cerr << error << "\n" << text;
        CHECK(SongText(back) == text);
        CHECK(back.Tracks.size() == song.Tracks.size() && back.VolumeDb == song.VolumeDb && back.SoftLimit == song.SoftLimit && back.Studio == song.Studio);
        for (size_t t = 0; t < std::min(back.Tracks.size(), song.Tracks.size()); ++t)
            CHECK(back.Tracks[t].Dials == song.Tracks[t].Dials && back.Tracks[t].DuckKey == song.Tracks[t].DuckKey &&
                  back.Tracks[t].Effects[0].Bypass == song.Tracks[t].Effects[0].Bypass && back.Tracks[t].Notes.size() == song.Tracks[t].Notes.size());
        if (seed <= 8)
        {
            MusicRenderResult a, b;
            const bool rendered = RenderSong(song, {}, a, error) && RenderSong(back, {}, b, error);
            CHECK(rendered);
            CHECK(SameBits(a.Interleaved, b.Interleaved));
        }
        CHECK(SongText(back, text) == text); // (nothing changed: not a byte)
    }

    // 3. The author's text stays where it still says the same.
    MusicSong song;
    CHECK(ParseSong(kEditSong, song, error));
    const std::string original = kEditSong;
    std::vector<std::string> written;
    CHECK(SongText(song, original, &written) == original && written.empty());
    {
        MusicSong changed = song;
        changed.Tempo = 104;
        changed.Tracks[0].GainDb = -6.0f; // its Play line stays
        changed.Tracks[1].Notes[2].Key += 1; // its Play line cannot
        const std::string text = SongText(changed, original, &written);
        CHECK(written == std::vector<std::string>{ "Arp" });
        CHECK(text.find("# Night music. Written by hand.\n# Second line.") == 0);
        CHECK(text.find("# The harmony\nChords:") != std::string::npos && text.find("  # sings\n") != std::string::npos);
        CHECK(text.find("Play: \"tune tune!0.8\"") != std::string::npos && text.find("Play: \"beat*\"") != std::string::npos);
        CHECK(text.find("arp*2") == std::string::npos);
        MusicSong back;
        CHECK(ParseSong(text, back, error) && SongText(back) == SongText(changed));
        std::string windows;
        for (char c : original)
            windows += c == '\n' ? std::string("\r\n") : std::string(1, c);
        const std::string crlf = SongText(changed, windows);
        CHECK(std::count(crlf.begin(), crlf.end(), '\r') == std::count(crlf.begin(), crlf.end(), '\n'));
        // Undone: the file as it was.
        CHECK(SongText(song, original) == original);
        // The longest track shorter, the song longer, a track gone, one added, one renamed: whatever it writes says the song.
        for (int what = 0; what < 6; ++what)
        {
            MusicSong other = song;
            if (what == 0) other.Tracks[0].Notes.resize(2);
            if (what == 1) other.LoopBeats = 64;
            if (what == 2) other.Tracks.erase(other.Tracks.begin());
            if (what == 3) other.Tracks.insert(other.Tracks.begin() + 1, RandomSong(5).Tracks[0]);
            if (what == 4) other.Tracks[1].Name = "Harp part";
            if (what == 5) { other.Loop = false; other.Swing = 0.3f; other.Master = { { AudioEffectType::EQ, {} } }; }
            if (what == 3) other.Tracks[1].DuckBy.clear();
            const std::string out = SongText(other, original, &written);
            CHECK(ParseSong(out, back, error, true));
            CHECK(SongText(back) == SongText(other));
            CHECK(out.find("# The harmony") != std::string::npos);
        }
        const std::vector<std::string> odd = { "{ Song: X, Tracks: [ { Name: A, Instrument: Harp, Notes: \"0 1 C4\" } ] }",
                                               "# top\nSong: X\nTracks: [ { Name: A, Instrument: Harp, Notes: \"0 1 C4\" } ]\n",
                                               "---\nTracks:\n- Name: A\n  Instrument: Harp\n  Notes: \"0 1 C4\"\n-\n  Name: B\n  Instrument: Harp" };
        for (const std::string& odds : odd)
        {
            MusicSong small;
            CHECK(ParseSong(odds, small, error));
            small.Tracks[0].Pan = 0.5f;
            small.Name = "Y";
            CHECK(ParseSong(SongText(small, odds), back, error) && SongText(back) == SongText(small));
        }
    }

    // 4. What this version does not know is a mistake for noxsound, and kept by an editor.
    {
        std::string newer = original;
        newer.insert(newer.find("Loop:"), "Sparkle: { Amount: 3 }\n");
        newer.replace(newer.find("Chorus: { Rate: 0.6 }"), 21, "Shimmer: { Rate: 0.6 }");
        newer.insert(newer.find("    Duck:"), "    Swell: 0.5\n");
        MusicSong read;
        CHECK(!ParseSong(newer, read, error));
        CHECK(ParseSong(newer, read, error, true));
        CHECK(SongText(read, newer) == newer);
        read.Tracks[3].Pan = 0.25f;
        read.Tracks[3].Instrument = "Theremin";
        const std::string text = SongText(read, newer);
        CHECK(text.find("Sparkle: { Amount: 3 }") != std::string::npos && text.find("Shimmer") != std::string::npos && text.find("Swell: 0.5") != std::string::npos);
        MusicSong back;
        CHECK(ParseSong(text, back, error, true) && back.Tracks[3].Instrument == "Theremin" && SongText(back) == SongText(read));
    }

    // 5. Damaged files are refused with a reason, never read as something else.
    for (size_t cut = 0; cut < original.size(); cut += 37)
    {
        MusicSong read;
        std::string damaged = original.substr(0, cut);
        ParseSong(damaged, read, error, true); // (must not crash; a song cut between tracks is still one)
        damaged = original;
        damaged[cut] = '\x01';
        ParseSong(damaged, read, error, true);
    }
    CHECK(!ParseSong("", song, error) && !ParseSong("just words", song, error) && !ParseSong("SoftLimit: true\n" + original, song, error));

    // 6. In steps: the same song, bit for bit.
    CHECK(ParseSong(kEditSong, song, error));
    {
        MusicRenderSettings settings;
        MusicRenderResult all;
        CHECK(RenderSong(song, settings, all, error));
        const MusicSong performed = PerformSong(song);
        std::vector<std::vector<float>> tracks;
        const size_t frames = SongFrames(performed, settings.SampleRate);
        std::vector<std::string> warnings;
        for (size_t t = 0; t < song.Tracks.size(); ++t)
        {
            MusicRenderSettings one = settings;
            one.OnlyTrack = static_cast<int32_t>(t);
            one.UnityTrackMix = one.VoicesOnly = true;
            MusicRenderResult voices;
            CHECK(RenderSong(song, one, voices, error));
            CHECK(RenderTrackEffects(performed, t, settings.SampleRate, frames, voices.Interleaved, warnings, error));
            tracks.push_back(std::move(voices.Interleaved));
        }
        MusicMixSettings mixing;
        mixing.Frames = frames;
        MusicRenderResult mixed;
        CHECK(MixTracks(performed, [&](size_t t) { return &tracks[t]; }, mixing, mixed, error));
        CHECK(SameBits(mixed.Interleaved, all.Interleaved) && mixed.Stems.size() == 2 && all.Stems.size() == 2);
    }

    // The same bits on one thread and on many, also when notes take each other's voices, in Legato and with drums.
    {
        MusicSong busy;
        busy.Tempo = 150.0;
        for (const char* name : { "Organ", "Classical Guitar", "Studio Kit", "Synth Lead" })
        {
            MusicTrack track;
            track.Name = track.Instrument = name;
            track.Drums = IsDrumKit(name);
            track.Voices = 3;
            track.Mode = std::string(name) == "Synth Lead" ? VoiceMode::Legato : VoiceMode::Poly;
            for (int n = 0; n < 60; ++n)
                track.Notes.push_back({ n * 0.125, 0.1 + (n % 7) * 0.2, track.Drums ? 35 + n % 14 : 45 + (n * 7) % 24, 0.4f + 0.01f * n });
            busy.Tracks.push_back(std::move(track));
        }
        MusicRenderSettings alone, many;
        alone.Threads = 1;
        many.Threads = 13;
        MusicRenderResult a, b;
        CHECK(RenderSong(busy, alone, a, error) && RenderSong(busy, many, b, error));
        CHECK(!a.Interleaved.empty() && a.StolenVoices > 20 && a.StolenVoices == b.StolenVoices && a.Voices == b.Voices && SameBits(a.Interleaved, b.Interleaved));
        std::atomic<bool> cancel{ true };
        many.Cancel = &cancel;
        CHECK(!RenderSong(busy, many, b, error) && error == "Cancelled.");
    }

    // 7. Bypass is as if the effect were not there; Auto-Pan goes from side to side.
    {
        MusicSong plain;
        plain.Tracks.push_back({});
        plain.Tracks[0].Instrument = "Organ";
        plain.Tracks[0].Notes.push_back({ 0.0, 8.0, 60, 0.8f });
        plain.SoftLimit = true;
        MusicSong bypassed = plain, panned = plain;
        bypassed.Tracks[0].Effects = { { AudioEffectType::Distortion, {}, true } };
        panned.Tracks[0].Effects = { { AudioEffectType::AutoPan, { { "Rate", 1.0f }, { "Depth", 1.0f } } } };
        MusicRenderResult a, b, c;
        CHECK(RenderSong(plain, {}, a, error) && RenderSong(bypassed, {}, b, error) && RenderSong(panned, {}, c, error));
        CHECK(SameBits(a.Interleaved, b.Interleaved));
        auto side = [&](double seconds)
        {
            double l = 0.0, r = 0.0;
            for (size_t i = 0; i < 2400; ++i)
            {
                const size_t at = (static_cast<size_t>(seconds * 48000.0) + i) * 2;
                l += std::fabs(c.Interleaved[at]);
                r += std::fabs(c.Interleaved[at + 1]);
            }
            return (r - l) / (r + l);
        };
        CHECK(side(1.23) > 0.9 && side(1.73) < -0.9);
    }
}
