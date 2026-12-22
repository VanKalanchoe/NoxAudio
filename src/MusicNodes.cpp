// The music nodes of the audio graph: Note Clip (notes over time -> a Notes wire) and Instrument (a Notes wire -> polyphonic
// sound: one voice of an instrument graph per sounding note, docs/Music_Studio_Plan_2026-12.md step 2c).
//
// A Notes wire carries note on / off events with their frame in the block (AudioNotes), as a MIDI note stream: the way Unreal's
// Harmonix plugin feeds its Fusion Sampler, and the "MIDI in" of a DAW's instrument track. The Instrument node owns the voices
// (MetaSounds itself has no polyphony inside one graph): Voices (1..32) of them at once, Mode Poly / Mono / Legato, and when a
// note needs a voice and none is left it takes one over as JUCE's Synthesiser::findVoiceToSteal chooses (Voices.h), fading the
// old note out over kStealFadeSeconds so it never clicks. A voice whose note ended keeps ringing (its release, a reverb's tail)
// until its graph finishes or has been silent for four blocks; only then is it free again.

#include "NoxAudio/AudioGraph.h"
#include "AudioLogInternal.h"
#include "NoxAudio/Music.h"
#include "NoxAudio/NodeGraphAsset.h"
#include "NoxAudio/NodeType.h"
#include "NoxAudio/Voices.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <iterator>
#include <new>
#include <string>
#include <vector>

namespace NoxAudio
{
    namespace
    {
        constexpr uint32_t N = kAudioGraphBlockFrames;

        template <typename Node>
        void RegisterMusicNode(NodeTypeDesc desc)
        {
            using State = typename Node::State;
            AudioNodeImpl impl;
            impl.StateSize = sizeof(State);
            impl.StateAlign = alignof(State);
            impl.Construct = [](void* memory) { new (memory) State(); };
            impl.Destroy = [](void* memory) { static_cast<State*>(memory)->~State(); };
            impl.Init = [](void* memory, AudioNodeSetup& setup) { Node::Init(*static_cast<State*>(memory), setup); };
            impl.Process = [](AudioNodeRun& run) { Node::Process(run, *static_cast<State*>(run.State)); };
            impl.Restart = [](void* memory, AudioNodeSetup& setup) { Node::Restart(*static_cast<State*>(memory), setup); };
            RegisterAudioNodeImpl(desc.TypeName, impl);
            NodeTypeRegistry::Register(std::move(desc));
        }

        float KeyFrequency(int32_t key) { return 440.0f * std::exp2((static_cast<float>(key) - 69.0f) / 12.0f); }

        // ---- Note Clip --------------------------------------------------------------------------------------------------------

        // Plays its notes (the Note List text, in beats at Tempo; ParseNoteClipText) from Play, or from the graph's start when Play has no wire. Notes is
        // the polyphonic stream; Frequency / Velocity / Note On / Note Off follow the latest note for a single-voice source (a
        // Flute node): Note Off fires when no note is held any more.
        struct NoteClip
        {
            struct State
            {
                std::vector<MusicNote> Notes;     // sorted by start
                std::vector<uint8_t> Held;        // per note: sounding
                uint32_t HeldCount = 0;
                double LengthBeats = 4.0;
                double Beat = 0.0;                // the clip's position
                bool Playing = false;
                bool Started = false;
                float Frequency = 0.0f, Velocity = 0.0f;
            };
            static void Init(State& state, AudioNodeSetup& setup)
            {
                std::string error;
                if (!ParseNoteClipText(setup.String("Note List"), state.Notes, error))
                    NOXAUDIO_WARN("Audio: a Note Clip's Note List: {} (the notes before it play)", error);
                state.Held.assign(state.Notes.size(), 0);
                const float length = setup.Float("Length", 0.0f);
                state.LengthBeats = length > 0.0f ? length : NoteClipLoopBeats(state.Notes);
                if (!state.Notes.empty())
                {
                    state.Frequency = KeyFrequency(state.Notes.front().Key);
                    state.Velocity = state.Notes.front().Velocity;
                }
            }

            // A pooled voice starting again (AudioGraphInstance::Restart): from the top, the notes kept (nothing allocated).
            static void Restart(State& state, AudioNodeSetup&)
            {
                std::fill(state.Held.begin(), state.Held.end(), uint8_t(0));
                state.HeldCount = 0;
                state.Beat = 0.0;
                state.Playing = false;
                state.Started = false;
                if (!state.Notes.empty())
                {
                    state.Frequency = KeyFrequency(state.Notes.front().Key);
                    state.Velocity = state.Notes.front().Velocity;
                }
            }

            struct Out
            {
                AudioNotes& Notes;
                AudioTriggers& On;
                AudioTriggers& Off;
            };
            static void EndNote(State& state, size_t i, uint32_t frame, Out& out)
            {
                if (!state.Held[i])
                    return;
                state.Held[i] = 0;
                out.Notes.Add({ static_cast<uint16_t>(frame), static_cast<uint8_t>(state.Notes[i].Key), false, 0.0f });
                if (--state.HeldCount == 0)
                    out.Off.Add(frame);
            }
            static void EndAll(State& state, uint32_t frame, Out& out)
            {
                for (size_t i = 0; i < state.Notes.size(); ++i)
                    EndNote(state, i, frame, out);
            }

            static void Process(AudioNodeRun& run, State& state)
            {
                Out out{ run.NotesOut(0), run.TriggerOut(2), run.TriggerOut(3) };
                AudioTriggers& finished = run.TriggerOut(5);
                const double tempo = std::clamp(static_cast<double>(run.Float(2)), 1.0, 1000.0);
                const double framesPerBeat = static_cast<double>(run.SampleRate()) * 60.0 / tempo;
                const bool loop = run.Bool(3);

                // Play / Stop at their frames; without a Play wire the clip starts with the graph.
                struct Command { uint32_t Frame; bool Play; };
                Command commands[kMaxTriggersPerBlock * 2 + 1];
                uint32_t commandCount = 0;
                if (!run.IsConnected(0) && !state.Started)
                    commands[commandCount++] = { 0, true };
                state.Started = true;
                const AudioTriggers& play = run.Trigger(0);
                const AudioTriggers& stop = run.Trigger(1);
                for (uint32_t i = 0; i < stop.Count; ++i)
                    commands[commandCount++] = { stop.Offsets[i], false };
                for (uint32_t i = 0; i < play.Count; ++i)
                    commands[commandCount++] = { play.Offsets[i], true };
                std::stable_sort(commands, commands + commandCount, [](const Command& a, const Command& b) { return a.Frame < b.Frame; });

                uint32_t frame = 0, next = 0;
                while (frame < N)
                {
                    while (next < commandCount && commands[next].Frame <= frame)
                    {
                        EndAll(state, frame, out);
                        state.Playing = commands[next].Play;
                        state.Beat = 0.0;
                        ++next;
                    }
                    const uint32_t until = next < commandCount ? commands[next].Frame : N;
                    if (!state.Playing)
                    {
                        frame = until;
                        continue;
                    }
                    // Play frames [frame, until), wrapping (or finishing) at the clip's end.
                    while (frame < until && state.Playing)
                    {
                        const double endBeat = state.Beat + static_cast<double>(until - frame) / framesPerBeat;
                        const double stopBeat = std::min(endBeat, state.LengthBeats);
                        auto frameOf = [&](double beat)
                        {
                            const double offset = std::floor((beat - state.Beat) * framesPerBeat + 1e-9);
                            return std::min<uint32_t>(until - 1, frame + static_cast<uint32_t>(std::max(0.0, offset)));
                        };
                        // Note Offs first (a key played again at the same frame ends, then starts).
                        for (size_t i = 0; i < state.Notes.size(); ++i)
                        {
                            const double end = state.Notes[i].Start + state.Notes[i].Length;
                            if (state.Held[i] && end >= state.Beat && end < stopBeat)
                                EndNote(state, i, frameOf(end), out);
                        }
                        for (size_t i = 0; i < state.Notes.size(); ++i)
                        {
                            const MusicNote& note = state.Notes[i];
                            if (note.Start < state.Beat || note.Start >= stopBeat)
                                continue;
                            const uint32_t at = frameOf(note.Start);
                            if (state.Held[i])
                                EndNote(state, i, at, out);
                            if (!out.Notes.Add({ static_cast<uint16_t>(at), static_cast<uint8_t>(std::clamp(note.Key, 0, 127)), true,
                                                 std::clamp(note.Velocity, 0.0f, 1.0f) }))
                                continue; // (more than kMaxNotesPerBlock events in one block: the rest are dropped)
                            state.Held[i] = 1;
                            ++state.HeldCount;
                            state.Frequency = KeyFrequency(note.Key);
                            state.Velocity = std::clamp(note.Velocity, 0.0f, 1.0f);
                            out.On.Add(at);
                        }
                        if (endBeat < state.LengthBeats)
                        {
                            state.Beat = endBeat;
                            frame = until;
                            break;
                        }
                        // The clip's end inside this stretch: notes still sounding end there; then loop or finish.
                        const uint32_t endFrame = std::min<uint32_t>(until, frame + static_cast<uint32_t>(std::ceil((state.LengthBeats - state.Beat) * framesPerBeat - 1e-9)));
                        EndAll(state, std::min(endFrame, N - 1), out);
                        state.Beat = 0.0;
                        if (!loop || state.LengthBeats <= 0.0)
                        {
                            state.Playing = false;
                            finished.Add(std::min(endFrame, N - 1));
                        }
                        frame = std::max(endFrame, frame + 1);
                    }
                    frame = std::max(frame, until);
                }
                run.SetFloat(1, state.Frequency);
                run.SetFloat(4, state.Velocity);
            }
        };

        // ---- Instrument -------------------------------------------------------------------------------------------------------

        // The Instrument property's choices: the built-in instruments, "Chip Drums" (a drum per key, General MIDI) and "Graph" (the
        // Graph property's .naudiograph, with the instrument parameters Frequency / Velocity / Note On / Note Off).
        constexpr const char* kChipDrums = "Chip Drums";
        constexpr const char* kGraphChoice = "Graph";

        // (Graph and Chip Drums first: the property is saved as an index, and built-in instruments added later go at the end.)
        std::vector<std::string> InstrumentChoices()
        {
            std::vector<std::string> choices = { kGraphChoice, kChipDrums };
            for (const std::string& name : BuiltInInstrumentNames())
                choices.push_back(name);
            return choices;
        }
        constexpr int32_t kDefaultInstrumentChoice = 3; // Square Lead

        // Built-in instruments are built once per program (they never change) and shared by every Instrument node.
        std::shared_ptr<const AudioGraphProgram> BuiltInProgram(const std::string& name)
        {
            static std::mutex mutex;
            static std::map<std::string, std::shared_ptr<const AudioGraphProgram>> programs;
            std::scoped_lock lock(mutex);
            if (const auto found = programs.find(name); found != programs.end())
                return found->second;
            NodeGraph graph;
            std::shared_ptr<const AudioGraphProgram> program;
            if (MakeBuiltInInstrument(name, graph))
            {
                std::vector<AssetHandle> missing;
                std::string error;
                program = AudioGraphProgram::Build(graph, missing, error);
            }
            programs[name] = program;
            return program;
        }

        struct Instrument
        {
            struct Sound
            {
                std::shared_ptr<const AudioGraphProgram> Program;
                int32_t Frequency = -1, Velocity = -1, NoteOn = -1, NoteOff = -1;
            };
            struct Voice
            {
                std::unique_ptr<AudioGraphInstance> Instance;
                uint32_t Sound = 0;
                int32_t Key = 60;
                bool Active = false;   // counts as one of the Voices (sounding, not being stolen)
                bool Held = false;     // its note has not ended
                bool Fading = false;   // stolen: fading out, then free
                uint64_t Started = 0;
                uint32_t QuietBlocks = 0;
                uint32_t FadeFrame = 0;  // (this block's frame the fade starts at)
                float FadeGain = 1.0f;
                bool Fresh = false;      // (restarted this block: kept if stolen in the same block)
            };
            struct State
            {
                std::vector<Sound> Sounds;
                std::vector<Voice> Pool;
                std::vector<VoiceCandidate> Candidates; // (scratch, sized at Init)
                std::vector<uint32_t> CandidateVoice;
                int8_t DrumSound[128] = {};             // Chip Drums: the sound per key, -1 none
                bool Drums = false;
                VoiceMode Mode = VoiceMode::Poly;
                uint32_t Limit = kDefaultVoices;
                uint32_t Seed = 1;
                uint64_t Counter = 0;
                float FadeStep = 1.0f / 240.0f;
            };

            static bool AddSound(State& state, std::shared_ptr<const AudioGraphProgram> program)
            {
                if (!program)
                    return false;
                Sound sound;
                sound.Frequency = program->FindParameter(kInstrumentFrequency);
                sound.Velocity = program->FindParameter(kInstrumentVelocity);
                sound.NoteOn = program->FindParameter(kInstrumentNoteOn);
                sound.NoteOff = program->FindParameter(kInstrumentNoteOff);
                sound.Program = std::move(program);
                state.Sounds.push_back(std::move(sound));
                return true;
            }

            static void Init(State& state, AudioNodeSetup& setup)
            {
                const std::vector<std::string> choices = InstrumentChoices();
                const int32_t choice = std::clamp(setup.Int("Instrument", kDefaultInstrumentChoice), 0, static_cast<int32_t>(choices.size()) - 1);
                // The graphs whose voices are being made on this thread: an instrument graph whose Instrument node plays that same
                // graph (directly or through others) would make voices forever, and every level multiplies the voices, so an
                // Instrument plays nothing then, or when three instrument graphs are already nested.
                static thread_local std::vector<uint64_t> making;
                static thread_local bool warned = false; // (once per outermost Instrument, not once per voice)
                if (making.empty())
                    warned = false;
                const uint64_t graph = choices[choice] == kGraphChoice ? setup.Handle("Graph") : 0;
                if (graph != 0 && (std::find(making.begin(), making.end(), graph) != making.end() || making.size() >= 3))
                {
                    if (!warned)
                        NOXAUDIO_WARN("Audio: an Instrument node plays the graph {} inside itself (or nested too deep); it stays silent", graph);
                    warned = true;
                    return;
                }
                making.push_back(graph);
                std::fill(std::begin(state.DrumSound), std::end(state.DrumSound), int8_t(-1));
                if (choices[choice] == kChipDrums)
                {
                    state.Drums = true;
                    std::map<std::string, int8_t> drums;
                    for (int32_t key = 0; key < 128; ++key)
                    {
                        const std::string drum = ChipDrumForKey(key);
                        if (drum.empty())
                            continue;
                        auto found = drums.find(drum);
                        if (found == drums.end() && AddSound(state, BuiltInProgram(drum)))
                            found = drums.emplace(drum, static_cast<int8_t>(state.Sounds.size() - 1)).first;
                        if (found != drums.end())
                            state.DrumSound[key] = found->second;
                    }
                }
                else if (choices[choice] == kGraphChoice)
                    AddSound(state, GetAudioGraphProgram(AssetHandle(setup.Handle("Graph"))));
                else
                    AddSound(state, BuiltInProgram(choices[choice]));

                state.Mode = static_cast<VoiceMode>(std::clamp(setup.Int("Mode", 0), 0, 2));
                state.Limit = state.Mode == VoiceMode::Poly ? static_cast<uint32_t>(std::clamp(setup.Int("Voices", kDefaultVoices), 1, kMaxVoices)) : 1u;
                state.Seed = setup.VoiceSeed();
                state.FadeStep = 1.0f / std::max(1.0f, std::round(kStealFadeSeconds * setup.SampleRate()));
                // Twice the voices per sound: a stolen voice fades out on its own instance while the new note starts on another.
                for (uint32_t s = 0; s < state.Sounds.size(); ++s)
                    for (uint32_t i = 0; i < state.Limit * 2; ++i)
                    {
                        Voice voice;
                        voice.Sound = s;
                        voice.Instance = std::make_unique<AudioGraphInstance>(state.Sounds[s].Program, setup.SampleRate(), state.Seed + i, nullptr);
                        setup.ShareStreams(*voice.Instance);
                        state.Pool.push_back(std::move(voice));
                    }
                state.Candidates.resize(state.Pool.size());
                state.CandidateVoice.resize(state.Pool.size());
                making.pop_back();
            }

            // The Instrument inside a pooled voice's graph starting again: every voice silent and free, the pool kept (its voices
            // are made once, in Init; nothing is allocated here).
            static void Restart(State& state, AudioNodeSetup& setup)
            {
                for (Voice& voice : state.Pool)
                {
                    voice.Active = voice.Held = voice.Fading = voice.Fresh = false;
                    voice.QuietBlocks = 0;
                    voice.FadeGain = 1.0f;
                }
                state.Counter = 0;
                state.Seed = setup.VoiceSeed();
            }

            static void StartFade(Voice& voice, uint32_t frame)
            {
                voice.Active = false;
                voice.Held = false;
                voice.Fading = true;
                voice.FadeFrame = frame;
            }

            static void NoteOn(State& state, const AudioNoteEvent& event, float pitch)
            {
                const int32_t soundIndex = state.Drums ? state.DrumSound[event.Key] : 0;
                if (soundIndex < 0 || soundIndex >= static_cast<int32_t>(state.Sounds.size()))
                    return;
                const Sound& sound = state.Sounds[soundIndex];

                // Legato: a held note glides to the new key (no new attack); its Note Off is now this key's.
                if (state.Mode == VoiceMode::Legato)
                    for (Voice& voice : state.Pool)
                        if (voice.Active && voice.Held && voice.Sound == static_cast<uint32_t>(soundIndex))
                        {
                            voice.Instance->SetParameter(sound.Frequency, KeyFrequency(event.Key));
                            voice.Key = event.Key;
                            return;
                        }

                // A voice over the limit gives way (fades out from this frame).
                uint32_t count = 0;
                for (uint32_t i = 0; i < state.Pool.size(); ++i)
                    if (state.Pool[i].Active)
                    {
                        state.Candidates[count] = { state.Pool[i].Key, state.Pool[i].Held, state.Pool[i].Started };
                        state.CandidateVoice[count++] = i;
                    }
                int32_t stolen = -1;
                if (count >= state.Limit)
                {
                    stolen = static_cast<int32_t>(state.CandidateVoice[ChooseVoiceToSteal(state.Candidates.data(), count, event.Key)]);
                    StartFade(state.Pool[stolen], event.Frame);
                }

                // A free instance of the sound; if every one is busy (many steals within a few ms), the oldest fading one is cut.
                Voice* target = nullptr;
                for (Voice& voice : state.Pool)
                    if (voice.Sound == static_cast<uint32_t>(soundIndex) && !voice.Active && !voice.Fading)
                    {
                        target = &voice;
                        break;
                    }
                if (!target)
                    for (Voice& voice : state.Pool)
                        if (voice.Sound == static_cast<uint32_t>(soundIndex) && voice.Fading && !voice.Fresh &&
                            (!target || voice.Started < target->Started))
                            target = &voice;
                if (!target)
                    return;

                const uint64_t number = state.Counter++;
                target->Instance->Restart(state.Seed + static_cast<uint32_t>(number) * 7919u + 1u);
                target->Instance->SetVoicePitch(pitch);
                target->Instance->SetParameter(sound.Frequency, KeyFrequency(event.Key));
                target->Instance->SetParameter(sound.Velocity, event.Velocity);
                target->Instance->FireParameter(sound.NoteOn, event.Frame);
                target->Key = event.Key;
                target->Active = true;
                target->Held = true;
                target->Fading = false;
                target->FadeGain = 1.0f;
                target->Started = number;
                target->QuietBlocks = 0;
                target->Fresh = true;
            }

            static void NoteOff(State& state, const AudioNoteEvent& event)
            {
                Voice* target = nullptr;
                for (Voice& voice : state.Pool)
                    if (voice.Active && voice.Held && voice.Key == event.Key && (!target || voice.Started < target->Started))
                        target = &voice;
                if (!target)
                    return; // (a note already taken over: stolen, or replaced in Mono / Legato)
                target->Held = false;
                const Sound& sound = state.Sounds[target->Sound];
                target->Instance->FireParameter(sound.NoteOff, event.Frame);
            }

            static void Process(AudioNodeRun& run, State& state)
            {
                float* left = run.AudioOut(0);
                float* right = run.AudioOut(1);
                std::memset(left, 0, sizeof(float) * N);
                std::memset(right, 0, sizeof(float) * N);
                for (Voice& voice : state.Pool)
                    voice.Fresh = false;

                const AudioNotes& notes = run.Notes(0);
                for (uint32_t e = 0; e < notes.Count; ++e)
                {
                    if (notes.Events[e].On)
                        NoteOn(state, notes.Events[e], run.VoicePitch());
                    else
                        NoteOff(state, notes.Events[e]);
                }

                int32_t sounding = 0;
                for (Voice& voice : state.Pool)
                {
                    if (!voice.Active && !voice.Fading)
                        continue;
                    const bool alive = voice.Instance->Process();
                    const float* l = voice.Instance->Left();
                    const float* r = voice.Instance->Right();
                    float peak = 0.0f;
                    if (voice.Fading)
                    {
                        float gain = voice.FadeGain;
                        for (uint32_t i = 0; i < N; ++i)
                        {
                            if (i >= voice.FadeFrame)
                                gain = std::max(0.0f, gain - state.FadeStep);
                            left[i] += l[i] * gain;
                            right[i] += r[i] * gain;
                        }
                        voice.FadeGain = gain;
                        voice.FadeFrame = 0;
                        if (gain <= 0.0f || !alive)
                            voice.Fading = false;
                        continue;
                    }
                    for (uint32_t i = 0; i < N; ++i)
                    {
                        left[i] += l[i];
                        right[i] += r[i];
                        peak = std::max(peak, std::max(std::fabs(l[i]), std::fabs(r[i])));
                    }
                    // Free once the graph finished, or after its Note Off when it has been silent for four blocks (its release
                    // and tail rang out: a Note Off never cuts them).
                    if (!alive)
                        voice.Active = false;
                    else if (!voice.Held)
                    {
                        voice.QuietBlocks = peak < 1.0e-4f ? voice.QuietBlocks + 1 : 0;
                        if (voice.QuietBlocks >= 4)
                            voice.Active = false;
                    }
                    if (voice.Active)
                        ++sounding;
                }
                run.SetInt(2, sounding);
            }
        };
    }

    void RegisterMusicNodeTypes()
    {
        RegisterSynthNodeTypes();
        RegisterPhysicalNodeTypes();
        {
            NodeTypeDesc desc;
            desc.TypeName = "Note Clip";
            desc.Domain = kAudioGraphDomain;
            desc.Category = "Music";
            desc.Inputs = { { "Play", "Trigger" }, { "Stop", "Trigger" }, { "Tempo", "Float" }, { "Loop", "Bool" } };
            desc.Outputs = { { "Notes", "Notes" }, { "Frequency", "Float" }, { "Note On", "Trigger" }, { "Note Off", "Trigger" },
                             { "Velocity", "Float" }, { "On Finished", "Trigger" } };
            desc.DefaultProperties = { { "Tempo", 120.0f }, { "Loop", false }, { "Note List", std::string("0 1 C4; 0 1 E4; 0 1 G4") }, { "Length", 0.0f } };
            desc.PropertyRanges["Tempo"] = { 20.0f, 400.0f };
            RegisterMusicNode<NoteClip>(std::move(desc));
        }
        {
            NodeTypeDesc desc;
            desc.TypeName = "Instrument";
            desc.Domain = kAudioGraphDomain;
            desc.Category = "Music";
            desc.Inputs = { { "Notes", "Notes" } };
            desc.Outputs = { { "Out Left", "Audio" }, { "Out Right", "Audio" }, { "Voices Sounding", "Int" } };
            desc.DefaultProperties = { { "Instrument", kDefaultInstrumentChoice }, { "Graph", uint64_t(0) }, { "Voices", int32_t(kDefaultVoices) },
                                       { "Mode", int32_t(0) } };
            desc.PropertyEnums["Instrument"] = InstrumentChoices();
            desc.PropertyEnums["Mode"] = { VoiceModeName(VoiceMode::Poly), VoiceModeName(VoiceMode::Mono), VoiceModeName(VoiceMode::Legato) };
            desc.PropertyAssetTypeHints["Graph"] = "AssetType::AudioGraph";
            desc.PropertyRanges["Voices"] = { 1.0f, static_cast<float>(kMaxVoices) };
            RegisterMusicNode<Instrument>(std::move(desc));
        }
    }
}
