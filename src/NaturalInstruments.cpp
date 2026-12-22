// Instruments as graphs of physical parts: what touches (Exciter), what sounds (String, Modal Resonator, Bowed Strings), what is heard of
// it (Body). Laid out left to right, so an opened graph reads like the instrument is played.

#include "NaturalInstruments.h"

#include "NoxAudio/AudioGraph.h"
#include "NoxAudio/Music.h"

#include <initializer_list>
#include <utility>

namespace NoxAudio
{
    namespace
    {
        using Properties = std::initializer_list<std::pair<const char*, NodeGraphValue>>;

        struct Builder
        {
            NodeGraph Graph = CreateEmptyAudioGraph();
            uint32_t Frequency = 0, Velocity = 0, NoteOn = 0, NoteOff = 0;

            Builder()
            {
                Frequency = Parameter(kInstrumentFrequency, false, 440.0f, 0.0f);
                Velocity = Parameter(kInstrumentVelocity, false, 0.8f, 110.0f);
                NoteOn = Parameter(kInstrumentNoteOn, true, 0.0f, 220.0f);
                NoteOff = Parameter(kInstrumentNoteOff, true, 0.0f, 330.0f);
            }
            uint32_t Node(const char* type, float x, float y, Properties properties = {})
            {
                GraphNode node;
                node.Id = Graph.NextNodeId++;
                node.TypeName = type;
                node.EditorPosition = { x, y };
                for (const auto& [name, value] : properties)
                    node.Properties[name] = value;
                Graph.Nodes.push_back(std::move(node));
                return Graph.Nodes.back().Id;
            }
            void Link(uint32_t from, uint32_t fromPin, uint32_t to, uint32_t toPin)
            {
                GraphLink link;
                link.FromNode = from;
                link.FromPin = fromPin;
                link.ToNode = to;
                link.ToPin = toPin;
                Graph.Links.push_back(std::move(link));
            }
            uint32_t Parameter(const char* name, bool trigger, float value, float y)
            {
                GraphParameter parameter;
                parameter.Name = name;
                parameter.DefaultValue = value;
                parameter.IsTrigger = trigger;
                Graph.Parameters.push_back(parameter);
                return Node(trigger ? "Get Trigger" : "Get Float", 0.0f, y, { { kParameterReferenceProperty, std::string(name) } });
            }
            void Place(uint32_t id, float x, float y)
            {
                for (GraphNode& node : Graph.Nodes)
                    if (node.Id == id)
                        node.EditorPosition = { x, y };
            }
            // Its left and right to the Output, On Done to Finished.
            void Finish(uint32_t stereo, uint32_t done, uint32_t donePin, float x)
            {
                Link(stereo, 0, Graph.OutputNode, 0);
                Link(stereo, 1, Graph.OutputNode, 1);
                Link(done, donePin, Graph.OutputNode, 2);
                Place(Graph.OutputNode, x, 100.0f);
            }

            // Exciter -> String, the string and the noise of the touch -> Body.
            void Stringed(Properties exciter, Properties string, Properties body)
            {
                const uint32_t touch = Node("Exciter", 260.0f, 0.0f, exciter);
                const uint32_t strings = Node("String", 560.0f, 40.0f, string);
                const uint32_t both = Node("Add (Audio)", 860.0f, 0.0f);
                const uint32_t box = Node("Body", 1040.0f, 0.0f, body);
                Link(NoteOn, 0, touch, 0);
                Link(Frequency, 0, touch, 1);
                Link(Velocity, 0, touch, 2);
                Link(touch, 0, strings, 0);
                Link(Frequency, 0, strings, 1);
                Link(NoteOn, 0, strings, 2);
                Link(NoteOff, 0, strings, 3);
                Link(Velocity, 0, strings, 4);
                Link(strings, 0, both, 0);
                Link(touch, 1, both, 1);
                Link(both, 0, box, 0);
                Finish(box, strings, 1, 1300.0f);
            }
        };

        void ClassicalGuitar(Builder& b)
        {
            b.Stringed({ { "Kind", int32_t(1) }, { "Contact Time", 0.6f }, { "Sensitivity", 1.0f }, { "Key Follow", 0.25f }, { "Noise", 0.05f }, { "Noise Tone", 1900.0f }, { "Noise Time", 0.035f },
                         { "Variation", 0.6f } },
                       { { "Strings", int32_t(2) }, { "Decay", 3.2f }, { "High Decay", 0.28f }, { "Decay Follow", 0.55f }, { "Stiffness", 0.4f }, { "Position", 0.19f }, { "Release", 0.13f },
                         { "Detune", 0.5f }, { "Second", 0.3f }, { "Tension", 7.0f }, { "Variation", 0.6f }, { "Level", 0.15f } },
                       { { "Kind", int32_t(0) }, { "Amount", 0.6f }, { "Brightness", 0.5f } });
        }

        void UprightPiano(Builder& b)
        {
            b.Stringed({ { "Kind", int32_t(0) }, { "Contact Time", 2.4f }, { "Sensitivity", 0.9f }, { "Key Follow", 0.6f }, { "Noise", 0.03f }, { "Noise Tone", 420.0f }, { "Noise Time", 0.07f },
                         { "Variation", 0.35f } },
                       { { "Strings", int32_t(3) }, { "Key Law", int32_t(1) }, { "Decay", 5.5f }, { "High Decay", 0.7f }, { "Decay Follow", 0.7f }, { "Stiffness", 3.5f }, { "Position", 0.12f },
                         { "Release", 0.16f }, { "Detune", 0.7f }, { "Second", 0.45f }, { "Tension", 0.0f }, { "Variation", 0.35f }, { "Level", 0.15f } },
                       { { "Kind", int32_t(2) }, { "Amount", 0.55f }, { "Brightness", 0.45f } });
        }

        void StringEnsemble(Builder& b)
        {
            const uint32_t players = b.Node("Bowed Strings", 300.0f, 0.0f, { { "Players", int32_t(6) }, { "Release", 0.8f }, { "Level", 0.4f } });
            const uint32_t body = b.Node("Body", 640.0f, 0.0f, { { "Kind", int32_t(1) }, { "Amount", 0.6f }, { "Brightness", 0.45f } });
            b.Link(b.Frequency, 0, players, 0);
            b.Link(b.NoteOn, 0, players, 1);
            b.Link(b.NoteOff, 0, players, 2);
            b.Link(b.Velocity, 0, players, 3);
            b.Link(players, 0, body, 0);
            b.Link(players, 1, body, 1);
            b.Finish(body, players, 2, 900.0f);
        }

        // A kit: every piece hears its own keys; together the keys cover the whole keyboard, so no note is left without an end.
        void HandPercussion(Builder& b)
        {
            constexpr uint32_t kPieces = 7;
            const uint32_t mixer = b.Node("Stereo Mixer", 1500.0f, 0.0f, { { kVariableInputCountProperty, int32_t(kPieces) } });
            const uint32_t done = b.Node("Trigger Any", 1500.0f, 700.0f, { { kVariableInputCountProperty, int32_t(kPieces) } });
            uint32_t piece = 0;
            const auto keys = [&](std::initializer_list<std::pair<int32_t, int32_t>> ranges) -> uint32_t
            {
                const float y = static_cast<float>(piece) * 420.0f;
                const uint32_t any = ranges.size() > 1 ? b.Node("Trigger Any", 460.0f, y, { { kVariableInputCountProperty, static_cast<int32_t>(ranges.size()) } }) : 0;
                uint32_t index = 0, last = 0;
                for (const auto& [low, high] : ranges)
                {
                    last = b.Node("Key Trigger", 240.0f, y + static_cast<float>(index) * 110.0f, { { "Low Key", low }, { "High Key", high } });
                    b.Link(b.NoteOn, 0, last, 0);
                    b.Link(b.Frequency, 0, last, 1);
                    if (any)
                        b.Link(last, 0, any, index);
                    ++index;
                }
                return any ? any : last;
            };
            const auto toMixer = [&](uint32_t node, uint32_t rightPin, uint32_t doneNode, uint32_t donePin, float volume)
            {
                b.Link(node, 0, mixer, piece * 6);
                b.Link(node, rightPin, mixer, piece * 6 + 1);
                for (GraphNode& other : b.Graph.Nodes)
                    if (other.Id == mixer)
                        other.Properties["Volume " + std::to_string(piece)] = volume;
                b.Link(doneNode, donePin, done, piece);
                ++piece;
            };
            // A drum: the hand -> the skin, both -> the shell, at its place in the picture.
            const auto drum = [&](std::initializer_list<std::pair<int32_t, int32_t>> ranges, Properties hand, Properties skin, float size, float pan, float volume)
            {
                const float y = static_cast<float>(piece) * 420.0f;
                const uint32_t trigger = keys(ranges);
                const uint32_t touch = b.Node("Exciter", 640.0f, y, hand);
                const uint32_t head = b.Node("Modal Resonator", 880.0f, y, skin);
                const uint32_t both = b.Node("Add (Audio)", 1090.0f, y);
                const uint32_t place = b.Node("Stereo Panner", 1090.0f, y + 120.0f, { { "Pan", pan } });
                const uint32_t shell = b.Node("Body", 1270.0f, y, { { "Kind", int32_t(3) }, { "Amount", 0.45f }, { "Size", size } });
                b.Link(trigger, 0, touch, 0);
                b.Link(b.Velocity, 0, touch, 2);
                b.Link(touch, 0, head, 0);
                b.Link(trigger, 0, head, 1);
                b.Link(b.Velocity, 0, head, 3);
                b.Link(head, 0, both, 0);
                b.Link(touch, 1, both, 1);
                b.Link(both, 0, place, 0);
                b.Link(place, 0, shell, 0);
                b.Link(place, 1, shell, 1);
                toMixer(shell, 1, head, 1, volume);
            };
            const auto shaker = [&](std::initializer_list<std::pair<int32_t, int32_t>> ranges, Properties beads, float volume)
            {
                const uint32_t trigger = keys(ranges);
                const uint32_t gourd = b.Node("Shaker", 880.0f, static_cast<float>(piece) * 420.0f, beads);
                b.Link(trigger, 0, gourd, 0);
                b.Link(b.Velocity, 0, gourd, 1);
                toMixer(gourd, 1, gourd, 2, volume);
            };

            // The flat hand in the middle of a big drum.
            drum({ { 0, 36 } }, { { "Contact Time", 5.0f }, { "Key Follow", 0.0f }, { "Noise", 0.2f }, { "Noise Tone", 420.0f }, { "Noise Time", 0.04f } },
                 { { "Model", int32_t(0) }, { "Frequency", 68.0f }, { "Decay", 0.55f }, { "High Damping", 1.1f }, { "Position", 0.12f }, { "Bend", 2.5f }, { "Level", 0.8f } }, 1.6f, 0.0f, 0.0f);
            // The slap: fingers at the edge, short and bright.
            drum({ { 37, 41 } }, { { "Contact Time", 0.6f }, { "Key Follow", 0.0f }, { "Noise", 1.5f }, { "Noise Tone", 2400.0f }, { "Noise Time", 0.045f } },
                 { { "Model", int32_t(1) }, { "Frequency", 330.0f }, { "Decay", 0.2f }, { "High Damping", 0.3f }, { "Position", 0.95f }, { "Bend", 0.6f }, { "Level", 0.5f } }, 0.9f, -0.1f, 0.0f);
            shaker({ { 42, 44 }, { 69, 70 } }, { { "Beads", 45.0f }, { "Tone", 6400.0f }, { "Resonance", 1.4f }, { "Decay", 0.09f }, { "Level", 0.22f } }, 0.0f);
            // Open tones of a pair of congas.
            drum({ { 45, 45 }, { 47, 48 }, { 64, 68 } }, { { "Contact Time", 1.9f }, { "Key Follow", 0.0f }, { "Noise", 0.3f }, { "Noise Tone", 1300.0f }, { "Noise Time", 0.025f } },
                 { { "Model", int32_t(1) }, { "Frequency", 175.0f }, { "Decay", 0.8f }, { "High Damping", 0.9f }, { "Position", 0.7f }, { "Bend", 1.0f }, { "Level", 0.55f } }, 1.15f, 0.25f, 0.0f);
            shaker({ { 46, 46 }, { 49, 49 }, { 51, 59 } }, { { "Beads", 70.0f }, { "Tone", 5600.0f }, { "Resonance", 1.2f }, { "Decay", 0.32f }, { "Level", 0.17f } }, 0.0f);
            drum({ { 50, 50 }, { 60, 63 } }, { { "Contact Time", 1.5f }, { "Key Follow", 0.0f }, { "Noise", 0.35f }, { "Noise Tone", 1700.0f }, { "Noise Time", 0.022f } },
                 { { "Model", int32_t(1) }, { "Frequency", 250.0f }, { "Decay", 0.45f }, { "High Damping", 0.85f }, { "Position", 0.7f }, { "Bend", 0.9f }, { "Level", 0.5f } }, 1.0f, -0.25f, 0.0f);
            // A stick on a block of wood.
            drum({ { 71, 127 } }, { { "Contact Time", 0.45f }, { "Key Follow", 0.0f }, { "Noise", 0.2f }, { "Noise Tone", 3200.0f }, { "Noise Time", 0.008f } },
                 { { "Model", int32_t(2) }, { "Frequency", 1050.0f }, { "Decay", 0.14f }, { "High Damping", 0.8f }, { "Position", 0.5f }, { "Bend", 0.0f }, { "Level", 0.95f } }, 0.5f, 0.15f, 0.0f);
            b.Finish(mixer, done, 0, 1800.0f);
        }

        struct Entry
        {
            const char* Name;
            void (*Build)(Builder&);
        };
        // (an Instrument node saves its choice as an index: new ones go at the end)
        constexpr Entry kEntries[] = { { "Classical Guitar", ClassicalGuitar }, { "Upright Piano", UprightPiano }, { "String Ensemble", StringEnsemble }, { "Hand Percussion", HandPercussion } };
    }

    const std::vector<std::string>& NaturalInstrumentNames()
    {
        static const std::vector<std::string> names = []()
        {
            std::vector<std::string> list;
            for (const Entry& entry : kEntries)
                list.push_back(entry.Name);
            return list;
        }();
        return names;
    }

    bool MakeNaturalInstrument(const std::string& name, NodeGraph& outGraph)
    {
        for (const Entry& entry : kEntries)
            if (name == entry.Name)
            {
                Builder builder;
                entry.Build(builder);
                outGraph = std::move(builder.Graph);
                return true;
            }
        return false;
    }
}
