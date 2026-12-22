// The instruments made of physical parts (NaturalInstruments.cpp): in tune, brighter and not only louder when played harder, no two
// notes the same, no click where a note is changed or let go, every voice ends, and what a voice costs.

#include <chrono>

void TestNaturalInstruments()
{
    constexpr float rate = 48000.0f;
    constexpr uint32_t B = kAudioGraphBlockFrames;
    struct Voice
    {
        std::vector<float> Mono;
        int32_t EndedAfter = -1; // blocks after Note Off
    };
    auto build = [](const char* name)
    {
        NodeGraph graph;
        CHECK(MakeBuiltInInstrument(name, graph));
        std::vector<AssetHandle> missing;
        std::string error;
        auto program = AudioGraphProgram::Build(graph, missing, error);
        CHECK(program != nullptr);
        if (!program)
            std::cerr << "  " << name << ": " << error << "\n";
        return program;
    };
    // `second` > 0: the frequency goes there half way, without a new Note On (Legato).
    auto play = [&](const std::shared_ptr<AudioGraphProgram>& program, int32_t key, float velocity, float heldSeconds, float restSeconds, uint32_t seed, int32_t second = 0)
    {
        auto hertz = [](int32_t k) { return 440.0f * std::exp2((static_cast<float>(k) - 69.0f) / 12.0f); };
        AudioGraphInstance instance(program, rate, seed, nullptr);
        Voice voice;
        instance.SetParameter(program->FindParameter(kInstrumentFrequency), hertz(key));
        instance.SetParameter(program->FindParameter(kInstrumentVelocity), velocity);
        instance.FireParameter(program->FindParameter(kInstrumentNoteOn), 10);
        const int32_t held = static_cast<int32_t>(heldSeconds * rate / B), all = held + static_cast<int32_t>(restSeconds * rate / B);
        for (int32_t block = 0; block < all; ++block)
        {
            if (second > 0 && block == held / 2)
                instance.SetParameter(program->FindParameter(kInstrumentFrequency), hertz(second));
            if (block == held)
                instance.FireParameter(program->FindParameter(kInstrumentNoteOff), 5);
            const bool goesOn = instance.Process();
            for (uint32_t n = 0; n < B; ++n)
                voice.Mono.push_back(0.5f * (instance.Left()[n] + instance.Right()[n]));
            if (!goesOn && voice.EndedAfter < 0)
                voice.EndedAfter = block - held;
        }
        return voice;
    };
    // The middle of the spectrum: the square root of (energy of the difference / energy), in Hz.
    auto brightness = [&](const std::vector<float>& x, size_t from, size_t count)
    {
        double energy = 1e-20, difference = 0.0;
        for (size_t i = from + 1; i < from + count; ++i)
        {
            energy += double(x[i]) * x[i];
            difference += double(x[i] - x[i - 1]) * (x[i] - x[i - 1]);
        }
        return std::sqrt(difference / energy) * rate / 6.2831853;
    };
    auto loudest = [](const std::vector<float>& x, size_t from, size_t to)
    {
        float peak = 0.0f;
        for (size_t i = from; i < std::min(to, x.size()); ++i)
            peak = std::max(peak, std::fabs(x[i]));
        return peak;
    };
    // The sharpest bend (second difference) of a stretch against its loudness: a click stands out of what the note itself has.
    auto sharpest = [](const std::vector<float>& x, size_t from, size_t to)
    {
        float bend = 0.0f;
        for (size_t i = from + 2; i < std::min(to, x.size()); ++i)
            bend = std::max(bend, std::fabs(x[i] - 2.0f * x[i - 1] + x[i - 2]));
        return bend;
    };

    struct Expected { const char* Name; double Cents; bool Rings; };
    for (const Expected& instrument : { Expected{ "Classical Guitar", 4.0, true }, Expected{ "Upright Piano", 5.0, true }, Expected{ "String Ensemble", 12.0, false } })
    {
        const auto program = build(instrument.Name);
        if (!program)
            continue;
        double worst = 0.0;
        for (int32_t key = 40; key <= 88; key += 4)
        {
            const Voice voice = play(program, key, 0.7f, 1.0f, 0.0f, 100 + key);
            const std::vector<float> steady(voice.Mono.begin() + 9600, voice.Mono.begin() + 9600 + 32768);
            const double cents = CentsOff(steady, 48000, 440.0 * std::pow(2.0, (key - 69) / 12.0));
            worst = std::max(worst, std::fabs(cents));
            if (std::fabs(cents) > instrument.Cents)
                std::cerr << "  " << instrument.Name << " key " << key << ": " << cents << " cents off\n";
            CHECK(std::fabs(cents) <= instrument.Cents);
        }

        const size_t early = instrument.Rings ? 600 : 24000;
        const Voice soft = play(program, 57, 0.25f, 1.0f, 0.0f, 5), loud = play(program, 57, 1.0f, 1.0f, 0.0f, 5);
        const double softHz = brightness(soft.Mono, early, 12000), loudHz = brightness(loud.Mono, early, 12000);
        const double range = 20.0 * std::log10(loudest(loud.Mono, 0, 48000) / loudest(soft.Mono, 0, 48000));
        CHECK(loudHz > softHz * 1.05);
        CHECK(range > 9.0 && range < 30.0);

        const Voice one = play(program, 57, 0.8f, 0.5f, 0.0f, 1), other = play(program, 57, 0.8f, 0.5f, 0.0f, 2);
        double apart = 0.0, whole = 1e-20;
        for (size_t i = 0; i < one.Mono.size(); ++i)
        {
            apart += double(one.Mono[i] - other.Mono[i]) * (one.Mono[i] - other.Mono[i]);
            whole += double(one.Mono[i]) * one.Mono[i];
        }
        CHECK(10.0 * std::log10(apart / whole) > -40.0); // two notes are two

        // Let go, and another note without a new touch: neither bends the wave sharper than the note did until then (a touched string is
        // sharpest at its start, a bowed one where it is loudest).
        for (int32_t key : { 43, 57, 72 })
        {
            const Voice slurred = play(program, key, 0.8f, 1.0f, 4.0f, 9, key + 3);
            const size_t change = static_cast<size_t>(0.5f * rate) / B * B - 256, off = static_cast<size_t>(rate) / B * B - 256;
            const float before = sharpest(slurred.Mono, 0, change), held = sharpest(slurred.Mono, 0, off);
            const float changed = sharpest(slurred.Mono, change, change + 4800), after = sharpest(slurred.Mono, off, off + 4800);
            const bool smooth = after <= held * 1.05f + 1e-4f && (instrument.Rings ? changed <= before * 1.05f + 1e-4f : changed <= sharpest(slurred.Mono, change + 4800, off) * 1.15f);
            CHECK(smooth);
            if (!smooth)
                std::cerr << "  " << instrument.Name << " key " << key << ": bends " << before << " before the change, " << changed << " at it, " << held << " held, " << after << " let go\n";
            CHECK(slurred.EndedAfter >= 0);
            if (slurred.EndedAfter < 0)
                std::cerr << "  " << instrument.Name << " key " << key << " does not end after its Note Off\n";
        }
        // The top of a piano has no dampers: held or not, it ends by itself.
        const Voice top = play(program, 100, 1.0f, 0.2f, 12.0f, 3);
        CHECK(top.EndedAfter >= 0);

        AudioGraphInstance instance(program, rate, 1, nullptr);
        instance.FireParameter(program->FindParameter(kInstrumentNoteOn), 0);
        const auto begun = std::chrono::steady_clock::now();
        for (int32_t block = 0; block < 1000; ++block)
            instance.Process();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
        const double share = 100.0 * seconds / (1000.0 * B / rate);
        CHECK(share < 6.0);
        std::printf("  %s: at most %.0f cents off, %.0f Hz soft %.0f Hz loud, %.1f dB between, a voice %.2f %% of a core\n", instrument.Name, worst, softHz, loudHz, range, share);
    }

    // The kit: every key is a piece that sounds, and ends by itself.
    if (const auto kit = build("Hand Percussion"))
    {
        double seconds = 0.0;
        for (int32_t key = 0; key <= 127; ++key)
        {
            const auto begun = std::chrono::steady_clock::now();
            const Voice hit = play(kit, key, 0.8f, 0.1f, 2.5f, 40 + key);
            seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - begun).count();
            const bool good = hit.EndedAfter >= 0 && loudest(hit.Mono, 0, hit.Mono.size()) > 0.01f && loudest(hit.Mono, 0, hit.Mono.size()) < 1.5f;
            if (!good)
                std::cerr << "  Hand Percussion key " << key << ": ended " << hit.EndedAfter << ", peak " << loudest(hit.Mono, 0, hit.Mono.size()) << "\n";
            CHECK(good);
        }
        std::printf("  Hand Percussion: a voice %.2f %% of a core\n", 100.0 * seconds / (128.0 * 2.6));
    }

    // The parts' dials are offered, reach their nodes, and do something.
    const InstrumentInfo* guitar = nullptr;
    for (const InstrumentInfo& info : InstrumentList())
        if (info.Name == "Classical Guitar")
            guitar = &info;
    CHECK(guitar && FindInstrumentDial(*guitar, "Position") >= 0 && FindInstrumentDial(*guitar, "Amount") >= 0 && FindInstrumentDial(*guitar, "Contact Time") >= 0);
    NodeGraph changed;
    CHECK(BuildInstrument("Classical Guitar", { { "Position", 0.05f }, { "String Level", 0.1f } }, {}, changed));
    int32_t found = 0;
    for (const GraphNode& node : changed.Nodes)
        if (node.TypeName == "String")
            found += std::get<float>(node.Properties.at("Position")) == 0.05f && std::get<float>(node.Properties.at("Level")) == 0.1f;
    CHECK(found == 1);
}
