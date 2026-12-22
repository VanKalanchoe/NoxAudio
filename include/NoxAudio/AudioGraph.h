#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AudioClip.h"
#include "AudioRef.h"
#include "CompiledGraph.h"
#include "NodeGraph.h"
#include "NodeGraphAsset.h"

namespace NoxAudio
{
    inline constexpr const char* kAudioGraphDomain = "AudioGraph";
    inline constexpr uint32_t kAudioGraphBlockFrames = 256;
    inline constexpr uint32_t kMaxTriggersPerBlock = 16;
    inline constexpr uint32_t kMaxNotesPerBlock = 64;

    enum class AudioPinType : uint8_t
    {
        Audio,
        Float,
        Int,
        Bool,
        Trigger,
        Notes // a stream of note on / off events (a "Notes" wire: a Note Clip -> an Instrument), as MIDI note messages
    };

    // One note event on a Notes wire: a key starts (On, with its velocity) or ends, at a frame of the block.
    struct AudioNoteEvent
    {
        uint16_t Frame = 0;     // 0 .. kAudioGraphBlockFrames - 1
        uint8_t Key = 60;       // MIDI key: 60 = C4, 69 = A4 (440 Hz)
        bool On = true;         // Note On / Note Off
        float Velocity = 0.8f;  // 0..1 (Note On)
    };

    // A block's note events, in frame order (events at the same frame keep the order they were added in). A block holds at most
    // kMaxNotesPerBlock events; Add drops the rest and returns false.
    struct AudioNotes
    {
        uint32_t Count = 0;
        AudioNoteEvent Events[kMaxNotesPerBlock] = {};

        bool Add(const AudioNoteEvent& event)
        {
            if (Count == kMaxNotesPerBlock)
                return false;
            uint32_t i = Count++;
            while (i > 0 && Events[i - 1].Frame > event.Frame)
            {
                Events[i] = Events[i - 1];
                --i;
            }
            Events[i] = event;
            return true;
        }
        bool Any() const { return Count > 0; }
        void Clear() { Count = 0; }
    };

    struct AudioTriggers
    {
        uint32_t Count = 0;
        uint16_t Offsets[kMaxTriggersPerBlock] = {};

        void Add(uint32_t frame)
        {
            if (Count == kMaxTriggersPerBlock)
                return;
            uint32_t i = Count++;
            while (i > 0 && Offsets[i - 1] > frame)
            {
                Offsets[i] = Offsets[i - 1];
                --i;
            }
            Offsets[i] = static_cast<uint16_t>(frame);
        }
        bool Any() const { return Count > 0; }
        void Clear() { Count = 0; }
    };

    class AudioGraphProgram;
    class AudioGraphInstance;

    class AudioNodeSetup
    {
    public:
        float Float(const std::string& name, float fallback = 0.0f) const;
        int32_t Int(const std::string& name, int32_t fallback = 0) const;
        bool Bool(const std::string& name, bool fallback = false) const;
        uint64_t Handle(const std::string& name) const;
        std::string String(const std::string& name) const;
        const NodeGraphCurve* Curve(const std::string& name) const;
        const AudioClip* Clip(uint64_t handle) const;
        AudioClipStream* CreateStream();
        // Lists another instance's clip streams as this instance's too (an Instrument node's voices), so whoever fills this
        // instance's streams (GetStreams) fills those.
        void ShareStreams(const AudioGraphInstance& inner);
        int32_t ParameterIndex(const std::string& name) const;
        float SampleRate() const { return m_SampleRate; }
        uint32_t VoiceSeed() const { return m_Seed; }
        uint32_t VariableCount() const { return m_VariableCount; }

    private:
        friend class AudioGraphInstance;
        const CompiledNode* m_Node = nullptr;
        const AudioGraphProgram* m_Program = nullptr;
        AudioGraphInstance* m_Instance = nullptr;
        float m_SampleRate = 48000.0f;
        uint32_t m_Seed = 1;
        uint32_t m_VariableCount = 0;
    };

    class AudioNodeRun
    {
    public:
        const float* Audio(uint32_t input) const;
        float Float(uint32_t input) const;
        int32_t Int(uint32_t input) const;
        bool Bool(uint32_t input) const;
        const AudioTriggers& Trigger(uint32_t input) const;
        const AudioNotes& Notes(uint32_t input) const;
        bool IsConnected(uint32_t input) const;

        float* AudioOut(uint32_t output) const;
        void SetFloat(uint32_t output, float value) const;
        void SetInt(uint32_t output, int32_t value) const;
        void SetBool(uint32_t output, bool value) const;
        AudioTriggers& TriggerOut(uint32_t output) const;
        AudioNotes& NotesOut(uint32_t output) const;

        uint32_t Frames() const { return kAudioGraphBlockFrames; }
        float SampleRate() const;
        float VoicePitch() const;
        bool IsFirstBlock() const;
        const float* BusInLeft() const;
        const float* BusInRight() const;
        float Parameter(int32_t index) const;
        const AudioTriggers& ParameterTrigger(int32_t index) const;
        uint32_t VariableCount() const { return m_VariableCount; }
        uint32_t InputCount() const { return m_InputCount; }
        void FinishVoice(uint32_t frame) const;
        void ReportStarvation() const;

        void* State = nullptr;

    private:
        friend class AudioGraphInstance;
        AudioGraphInstance* m_Instance = nullptr;
        const uint32_t* m_Inputs = nullptr;
        const uint32_t* m_Outputs = nullptr;
        uint32_t m_InputCount = 0;
        uint32_t m_VariableCount = 0;
        uint32_t m_NodeIndex = 0;
    };

    struct AudioNodeImpl
    {
        size_t StateSize = 0;
        size_t StateAlign = alignof(std::max_align_t);
        void (*Construct)(void* state) = nullptr;
        void (*Destroy)(void* state) = nullptr;
        void (*Init)(void* state, AudioNodeSetup& setup) = nullptr;
        void (*Process)(AudioNodeRun& run) = nullptr;
        // Optional: puts a node's state back as Construct + Init left it, without allocating (AudioGraphInstance::Restart). Nodes
        // without it are destroyed, constructed and initialised again.
        void (*Restart)(void* state, AudioNodeSetup& setup) = nullptr;
    };

    void RegisterAudioNodeImpl(const std::string& typeName, const AudioNodeImpl& impl);
    const AudioNodeImpl* FindAudioNodeImpl(const std::string& typeName);
    AudioPinType AudioPinTypeFromName(const std::string& name);

    class AudioGraphProgram
    {
    public:
        struct Node
        {
            const AudioNodeImpl* Impl = nullptr;
            uint32_t CompiledIndex = 0;
            uint32_t FirstInput = 0;
            uint32_t InputCount = 0;
            uint32_t FirstOutput = 0;
            uint32_t OutputCount = 0;
            size_t StateOffset = 0;
            uint32_t VariableCount = 0;
            uint64_t ConnectedMask = 0;
        };
        struct Constant
        {
            uint32_t Slot = 0;
            float Value = 0.0f;
            uint32_t Node = 0;
            uint32_t Input = 0;
        };
        struct Parameter
        {
            std::string Name;
            AudioPinType Type = AudioPinType::Float;
            float Default = 0.0f;
        };

        static std::shared_ptr<AudioGraphProgram> Build(const NodeGraph& graph, std::vector<AssetHandle>& outMissing, std::string& outError,
                                                        std::vector<std::pair<AssetHandle, uint32_t>>* outDependencies = nullptr);
        static void CollectClips(const NodeGraph& graph, std::vector<AssetHandle>& outClips);

        int32_t FindParameter(const std::string& name) const;
        bool LiteralChanges(const AudioGraphProgram& newer, std::vector<std::pair<uint32_t, float>>& outChanges) const;
        const std::vector<Parameter>& GetParameters() const { return m_Parameters; }
        const AudioClip* FindClip(uint64_t handle) const;

    private:
        friend class AudioGraphInstance;
        friend class AudioNodeSetup;
        friend class AudioNodeRun;
        CompiledGraph m_Compiled;
        std::vector<Node> m_Nodes;
        std::vector<uint32_t> m_PinSlots;
        std::vector<Constant> m_Constants;
        std::vector<uint32_t> m_OutputTriggerSlots;
        std::vector<uint32_t> m_OutputNoteSlots;
        uint32_t m_AudioSlots = 0;
        uint32_t m_ValueSlots = 0;
        uint32_t m_TriggerSlots = 0;
        uint32_t m_NoteSlots = 0;
        size_t m_StateBytes = 0;
        std::vector<Parameter> m_Parameters;
        int32_t m_OutputNode = -1;
        bool m_StereoOutput = false;
        std::unordered_map<uint64_t, Ref<AudioClip>> m_Clips;
    };

    class AudioGraphInstance
    {
    public:
        AudioGraphInstance(std::shared_ptr<const AudioGraphProgram> program, float sampleRate, uint32_t seed,
                           const std::unordered_map<std::string, NodeGraphValue>* parameterOverrides);
        ~AudioGraphInstance();
        AudioGraphInstance(const AudioGraphInstance&) = delete;
        AudioGraphInstance& operator=(const AudioGraphInstance&) = delete;

        void SetParameter(int32_t index, float value);
        // Fires a trigger parameter in the next Process() block, at `frame` (0 .. kAudioGraphBlockFrames - 1) of that block.
        void FireParameter(int32_t index, uint32_t frame = 0);
        void SetConstant(uint32_t slot, float value) { if (slot < m_Values.size()) m_Values[slot] = value; }
        void SetVoicePitch(float pitch) { m_VoicePitch = pitch; }
        // What the Bus Input node gives in the next Process(): one block (kAudioGraphBlockFrames) a side, null for silence. The
        // memory is the caller's and only read in Process(): set it before every one, or it plays the same block again.
        void SetBusInput(const float* left, const float* right) { m_BusInLeft = left; m_BusInRight = right; }
        // Starts the instance again as a new one with this seed (parameters back to their defaults, every node's state as new),
        // reusing its memory: an Instrument node's pooled voices start notes this way on the mixer thread. Clip players get the
        // streams they had back (nothing new to fill). Nothing is allocated unless a node has no Restart hook and allocates in its
        // Init (it is destroyed and initialised again).
        void Restart(uint32_t seed);
        bool Process();
        const float* Left() const { return m_Left.data(); }
        const float* Right() const { return m_Right.data(); }
        uint64_t TakeStarvations() { const uint64_t count = m_Starvations; m_Starvations = 0; return count; }

        const std::vector<std::shared_ptr<AudioClipStream>>& GetStreams() const { return m_Streams; }
        const AudioGraphProgram& GetProgram() const { return *m_Program; }

        float* AudioSlot(uint32_t slot) { return m_Audio.data() + static_cast<size_t>(slot) * kAudioGraphBlockFrames; }
        float& ValueSlot(uint32_t slot) { return m_Values[slot]; }
        AudioTriggers& TriggerSlot(uint32_t slot) { return m_Triggers[slot]; }
        AudioNotes& NoteSlot(uint32_t slot) { return m_Notes[slot]; }

    private:
        friend class AudioNodeRun;
        friend class AudioNodeSetup;
        std::shared_ptr<const AudioGraphProgram> m_Program;
        float m_SampleRate = 48000.0f;
        float m_VoicePitch = 1.0f;
        const float* m_BusInLeft = nullptr;
        const float* m_BusInRight = nullptr;
        bool m_FirstBlock = true;
        bool m_Finished = false;
        uint32_t m_FinishFrame = kAudioGraphBlockFrames;
        uint64_t m_Starvations = 0;
        std::vector<float> m_Audio;
        std::vector<float> m_Values;
        std::vector<AudioTriggers> m_Triggers;
        std::vector<AudioNotes> m_Notes;
        std::vector<float> m_ParameterValues;
        std::vector<uint16_t> m_ParameterFired; // 0: not fired, else the frame + 1
        std::vector<AudioTriggers> m_ParameterTriggers;
        std::vector<float> m_Left, m_Right;
        std::unique_ptr<std::byte[]> m_State;
        std::vector<std::shared_ptr<AudioClipStream>> m_Streams;
        std::vector<float> m_ParameterStart; // (the parameters' values at construction: defaults and overrides)
        size_t m_StreamsReused = 0;          // (during Restart: CreateStream hands out the streams the nodes had, in order)
        bool m_Restarting = false;
        void InitNodes(uint32_t seed, bool restart);
    };

    inline const float* AudioNodeRun::BusInLeft() const { return m_Instance->m_BusInLeft; }
    inline const float* AudioNodeRun::BusInRight() const { return m_Instance->m_BusInRight; }
    inline const float* AudioNodeRun::Audio(uint32_t input) const { return m_Instance->AudioSlot(m_Inputs[input]); }
    inline float AudioNodeRun::Float(uint32_t input) const { return m_Instance->ValueSlot(m_Inputs[input]); }
    inline int32_t AudioNodeRun::Int(uint32_t input) const { return static_cast<int32_t>(m_Instance->ValueSlot(m_Inputs[input])); }
    inline bool AudioNodeRun::Bool(uint32_t input) const { return m_Instance->ValueSlot(m_Inputs[input]) != 0.0f; }
    inline const AudioTriggers& AudioNodeRun::Trigger(uint32_t input) const { return m_Instance->TriggerSlot(m_Inputs[input]); }
    inline const AudioNotes& AudioNodeRun::Notes(uint32_t input) const { return m_Instance->NoteSlot(m_Inputs[input]); }
    inline AudioNotes& AudioNodeRun::NotesOut(uint32_t output) const { return m_Instance->NoteSlot(m_Outputs[output]); }
    inline float* AudioNodeRun::AudioOut(uint32_t output) const { return m_Instance->AudioSlot(m_Outputs[output]); }
    inline void AudioNodeRun::SetFloat(uint32_t output, float value) const { m_Instance->ValueSlot(m_Outputs[output]) = value; }
    inline void AudioNodeRun::SetInt(uint32_t output, int32_t value) const { m_Instance->ValueSlot(m_Outputs[output]) = static_cast<float>(value); }
    inline void AudioNodeRun::SetBool(uint32_t output, bool value) const { m_Instance->ValueSlot(m_Outputs[output]) = value ? 1.0f : 0.0f; }
    inline AudioTriggers& AudioNodeRun::TriggerOut(uint32_t output) const { return m_Instance->TriggerSlot(m_Outputs[output]); }

    std::shared_ptr<const AudioGraphProgram> GetAudioGraphProgram(AssetHandle graph, std::string* outError = nullptr);

    void RegisterAudioGraphNodeTypes();
    void RegisterMusicNodeTypes(); // Note Clip, Instrument (MusicNodes.cpp; RegisterAudioGraphNodeTypes calls it)
    void RegisterSynthNodeTypes(); // Synth Voice, FM Voice, Plucked String, Struck Voice, Drum Voice (SynthNodes.cpp; RegisterMusicNodeTypes calls it)
    void RegisterPhysicalNodeTypes(); // Exciter, String, Modal Resonator, Body, Bowed Strings, Shaker, Key Trigger (PhysicalNodes.cpp)
    NodeGraph CreateEmptyAudioGraph();
}

