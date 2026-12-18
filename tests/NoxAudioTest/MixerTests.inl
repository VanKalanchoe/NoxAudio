// Mixer node tests (Volume in dB, Mute, Solo per input; the version 1 -> 2 upgrade). Included by main.cpp inside its anonymous
// namespace: uses CHECK.

    struct MixerTestGraph
    {
        NodeGraph Graph = CreateEmptyAudioGraph();
        uint32_t Add(const char* type, std::initializer_list<std::pair<const char*, NodeGraphValue>> properties = {})
        {
            GraphNode node;
            node.Id = Graph.NextNodeId++;
            node.TypeName = type;
            for (const auto& [name, value] : properties)
                node.Properties[name] = value;
            Graph.Nodes.push_back(std::move(node));
            return Graph.Nodes.back().Id;
        }
        void Link(uint32_t from, uint32_t fromPin, uint32_t to, uint32_t toPin) { Graph.Links.push_back({ from, fromPin, to, toPin }); }
        GraphNode* Find(uint32_t id)
        {
            for (GraphNode& node : Graph.Nodes)
                if (node.Id == id)
                    return &node;
            return nullptr;
        }
    };

    // `blocks` blocks of a graph's left (and right) output; `between(block, instance)` runs before each block.
    struct Rendered { std::vector<float> Left, Right; bool Built = false; };
    Rendered RenderGraphBlocks(const NodeGraph& graph, uint32_t blocks,
                               const std::function<void(uint32_t, AudioGraphInstance&, const AudioGraphProgram&)>& between = {})
    {
        Rendered out;
        std::vector<AssetHandle> missing;
        std::string error;
        auto program = AudioGraphProgram::Build(graph, missing, error);
        if (!program)
        {
            std::cerr << "  Build: " << error << "\n";
            return out;
        }
        out.Built = true;
        AudioGraphInstance instance(program, 48000.0f, 7, nullptr);
        for (uint32_t b = 0; b < blocks; ++b)
        {
            if (between)
                between(b, instance, *program);
            instance.Process();
            out.Left.insert(out.Left.end(), instance.Left(), instance.Left() + kAudioGraphBlockFrames);
            out.Right.insert(out.Right.end(), instance.Right(), instance.Right() + kAudioGraphBlockFrames);
        }
        return out;
    }

    // One oscillator alone (the reference a mixer's input is checked against).
    std::vector<float> RenderOscillator(float frequency, uint32_t blocks)
    {
        MixerTestGraph g;
        const uint32_t osc = g.Add("Oscillator", { { "Frequency", frequency } });
        g.Link(osc, 0, g.Graph.OutputNode, 0);
        g.Link(osc, 0, g.Graph.OutputNode, 1);
        return RenderGraphBlocks(g.Graph, blocks).Left;
    }

    // Max |out - (a * ga + b * gb)| over the samples.
    float MixError(const std::vector<float>& out, const std::vector<float>& a, float ga, const std::vector<float>& b, float gb)
    {
        float worst = out.size() == a.size() && a.size() == b.size() ? 0.0f : 1e9f;
        for (size_t i = 0; i < std::min({ out.size(), a.size(), b.size() }); ++i)
            worst = std::max(worst, std::fabs(out[i] - (a[i] * ga + b[i] * gb)));
        return worst;
    }

    void TestMixerNode()
    {
        std::cout << "[Test] Mixer node: Volume (dB), Mute, Solo per input, version 1 graphs upgraded...\n";
        RegisterAudioGraphNodeTypes();
        constexpr uint32_t blocks = 4;
        const std::vector<float> a = RenderOscillator(440.0f, blocks), b = RenderOscillator(1000.0f, blocks);
        CHECK(a.size() == blocks * kAudioGraphBlockFrames && b.size() == a.size());

        const NodeTypeDesc* mixerType = NodeTypeRegistry::Find(kAudioGraphDomain, "Mixer");
        CHECK(mixerType && mixerType->Version == 2);
        if (mixerType)
        {
            // Version 2's pins: In, Gain, Volume, Mute, Solo per input.
            const NodePinList pins = ResolveNodePins(*mixerType, { { kVariableInputCountProperty, int32_t(2) } });
            CHECK(pins.Inputs.size() == 10);
            if (pins.Inputs.size() == 10)
            {
                CHECK(pins.Inputs[0].Name == "In 0" && pins.Inputs[1].Name == "Gain 0" && pins.Inputs[2].Name == "Volume 0");
                CHECK(pins.Inputs[3].Name == "Mute 0" && pins.Inputs[3].Type == "Bool" && pins.Inputs[4].Name == "Solo 0");
                CHECK(pins.Inputs[5].Name == "In 1");
            }
        }

        // A mixer of the two oscillators with these properties.
        const auto mix = [&](std::initializer_list<std::pair<const char*, NodeGraphValue>> properties)
        {
            MixerTestGraph g;
            const uint32_t oa = g.Add("Oscillator", { { "Frequency", 440.0f } });
            const uint32_t ob = g.Add("Oscillator", { { "Frequency", 1000.0f } });
            const uint32_t m = g.Add("Mixer", properties);
            g.Link(oa, 0, m, 0);
            g.Link(ob, 0, m, 5);
            g.Link(m, 0, g.Graph.OutputNode, 0);
            g.Link(m, 0, g.Graph.OutputNode, 1);
            return RenderGraphBlocks(g.Graph, blocks).Left;
        };

        // 1. Defaults (0 dB, not muted, not soloed): exactly the sum, as version 1 mixed.
        {
            const std::vector<float> out = mix({});
            CHECK(MixError(out, a, 1.0f, b, 1.0f) == 0.0f);
        }
        // 2. -6.02 dB halves: 10^(-6.0206 / 20) = 0.5.
        {
            const float half = AudioDSP::DbToGain(-6.0206f);
            CHECK(std::fabs(half - 0.5f) < 1e-5f);
            const std::vector<float> out = mix({ { "Volume 0", -6.0206f } });
            CHECK(MixError(out, a, half, b, 1.0f) < 1e-6f);
            CHECK(MixError(out, a, 0.5f, b, 1.0f) < 1e-5f);
            // Gain (linear) and Volume (dB) multiply: 0.5 * -6.02 dB = a quarter.
            const std::vector<float> both = mix({ { "Gain 0", 0.5f }, { "Volume 0", -6.0206f } });
            CHECK(MixError(both, a, 0.5f * half, b, 1.0f) < 1e-6f);
            // +6.02 dB doubles.
            const std::vector<float> loud = mix({ { "Volume 1", 6.0206f } });
            CHECK(MixError(loud, a, 1.0f, b, 2.0f) < 1e-5f);
        }
        // 3. At or below -80 dB (the fader's bottom) the input is silent.
        {
            const std::vector<float> out = mix({ { "Volume 0", -80.0f } });
            CHECK(MixError(out, a, 0.0f, b, 1.0f) == 0.0f);
        }
        // 4. Mute silences its input only.
        {
            const std::vector<float> out = mix({ { "Mute 0", true } });
            CHECK(MixError(out, a, 0.0f, b, 1.0f) == 0.0f);
            const std::vector<float> both = mix({ { "Mute 0", true }, { "Mute 1", true } });
            CHECK(MixError(both, a, 0.0f, b, 0.0f) == 0.0f);
        }
        // 5. Solo: only the soloed inputs are heard; several can be soloed; a muted input stays silent soloed or not.
        {
            CHECK(MixError(mix({ { "Solo 1", true } }), a, 0.0f, b, 1.0f) == 0.0f);
            CHECK(MixError(mix({ { "Solo 0", true } }), a, 1.0f, b, 0.0f) == 0.0f);
            CHECK(MixError(mix({ { "Solo 0", true }, { "Solo 1", true } }), a, 1.0f, b, 1.0f) == 0.0f);
            CHECK(MixError(mix({ { "Solo 0", true }, { "Mute 0", true } }), a, 0.0f, b, 0.0f) == 0.0f);
            CHECK(MixError(mix({ { "Solo 1", true }, { "Volume 1", -6.0206f } }), a, 0.0f, b, AudioDSP::DbToGain(-6.0206f)) < 1e-6f);
        }
        // 6. A mute switched while playing (a Bool graph parameter into Mute 0) ramps across one block, then is silent: no click.
        {
            MixerTestGraph g;
            GraphParameter parameter;
            parameter.Name = "Muted";
            parameter.DefaultValue = false;
            g.Graph.Parameters.push_back(parameter);
            const uint32_t get = g.Add("Get Bool", { { kParameterReferenceProperty, std::string("Muted") } });
            const uint32_t oa = g.Add("Oscillator", { { "Frequency", 440.0f } });
            const uint32_t ob = g.Add("Oscillator", { { "Frequency", 1000.0f } });
            const uint32_t m = g.Add("Mixer");
            g.Link(oa, 0, m, 0);
            g.Link(get, 0, m, 3);
            g.Link(ob, 0, m, 5);
            g.Link(m, 0, g.Graph.OutputNode, 0);
            g.Link(m, 0, g.Graph.OutputNode, 1);
            const Rendered out = RenderGraphBlocks(g.Graph, blocks, [](uint32_t block, AudioGraphInstance& instance, const AudioGraphProgram& program)
            {
                if (block == 1)
                    instance.SetParameter(program.FindParameter("Muted"), 1.0f);
            });
            CHECK(out.Built);
            constexpr uint32_t n = kAudioGraphBlockFrames;
            if (out.Left.size() == blocks * n)
            {
                float worst0 = 0.0f, worstRamp = 0.0f, worstAfter = 0.0f;
                for (uint32_t i = 0; i < n; ++i)
                    worst0 = std::max(worst0, std::fabs(out.Left[i] - (a[i] + b[i])));
                for (uint32_t i = 0; i < n; ++i)
                {
                    const float g = 1.0f - static_cast<float>(i) / static_cast<float>(n);
                    worstRamp = std::max(worstRamp, std::fabs(out.Left[n + i] - (a[n + i] * g + b[n + i])));
                }
                for (uint32_t i = 2 * n; i < blocks * n; ++i)
                    worstAfter = std::max(worstAfter, std::fabs(out.Left[i] - b[i]));
                CHECK(worst0 == 0.0f);
                CHECK(worstRamp < 1e-5f);
                CHECK(worstAfter == 0.0f);
            }
        }
        // 7. Stereo Mixer: In Left, In Right, Gain, Volume, Mute, Solo per input.
        {
            MixerTestGraph g;
            const uint32_t oa = g.Add("Oscillator", { { "Frequency", 440.0f } });
            const uint32_t ob = g.Add("Oscillator", { { "Frequency", 1000.0f } });
            const uint32_t m = g.Add("Stereo Mixer", { { "Solo 1", true }, { "Volume 1", -6.0206f } });
            g.Link(oa, 0, m, 0);
            g.Link(oa, 0, m, 1);
            g.Link(ob, 0, m, 6);
            g.Link(ob, 0, m, 7);
            g.Link(m, 0, g.Graph.OutputNode, 0);
            g.Link(m, 1, g.Graph.OutputNode, 1);
            const Rendered out = RenderGraphBlocks(g.Graph, blocks);
            const float half = AudioDSP::DbToGain(-6.0206f);
            CHECK(MixError(out.Left, a, 0.0f, b, half) < 1e-6f);
            CHECK(MixError(out.Right, a, 0.0f, b, half) < 1e-6f);
        }
        // 8. A version 1 graph (pins In, Gain per input; In Left, In Right, Gain for stereo) is upgraded: its wires move to the
        //    pins of the same name and it sounds as before (Gain 0 = 0.25 from a wired parameter, the second input at pin 2 then).
        {
            MixerTestGraph g;
            GraphParameter parameter;
            parameter.Name = "Level";
            parameter.DefaultValue = 0.25f;
            g.Graph.Parameters.push_back(parameter);
            const uint32_t get = g.Add("Get Float", { { kParameterReferenceProperty, std::string("Level") } });
            const uint32_t oa = g.Add("Oscillator", { { "Frequency", 440.0f } });
            const uint32_t ob = g.Add("Oscillator", { { "Frequency", 1000.0f } });
            const uint32_t m = g.Add("Mixer", { { kVariableInputCountProperty, int32_t(2) }, { "Gain 0", 1.0f }, { "Gain 1", 0.5f } });
            const uint32_t s = g.Add("Stereo Mixer", { { kVariableInputCountProperty, int32_t(2) } });
            g.Find(m)->TypeVersion = 1;
            g.Find(s)->TypeVersion = 1;
            g.Link(oa, 0, m, 0);  // In 0
            g.Link(get, 0, m, 1); // Gain 0
            g.Link(ob, 0, m, 2);  // In 1
            g.Link(m, 0, s, 3);   // In Left 1
            g.Link(m, 0, s, 4);   // In Right 1
            g.Link(s, 0, g.Graph.OutputNode, 0);
            g.Link(s, 1, g.Graph.OutputNode, 1);
            CHECK(UpgradeGraphNodes(g.Graph) == 2);
            CHECK(g.Find(m)->TypeVersion == 0 && g.Find(s)->TypeVersion == 0);
            std::vector<uint32_t> toMixer, toStereo;
            for (const GraphLink& link : g.Graph.Links)
            {
                if (link.ToNode == m)
                    toMixer.push_back(link.ToPin);
                if (link.ToNode == s)
                    toStereo.push_back(link.ToPin);
            }
            CHECK((toMixer == std::vector<uint32_t>{ 0, 1, 5 }));
            CHECK((toStereo == std::vector<uint32_t>{ 6, 7 }));
            CHECK(UpgradeGraphNodes(g.Graph) == 0); // once only
            const Rendered out = RenderGraphBlocks(g.Graph, blocks);
            CHECK(MixError(out.Left, a, 0.25f, b, 0.5f) == 0.0f);
            CHECK(MixError(out.Right, a, 0.25f, b, 0.5f) == 0.0f);
        }
    }
