#pragma once

// A game's music on the AudioEngine: one piece at a time, equal-power cross-fades between pieces, and layers -- clips of one length
// that play in step (a calm base, a combat layer on top), each with a volume that fades on its own.

#include <string>
#include <string_view>
#include <vector>

#include "AudioClip.h"
#include "AudioRef.h"
#include "AudioTypes.h"

namespace NoxAudio
{
    struct MusicPiece
    {
        struct Layer
        {
            std::string Name;     // "": the base
            Ref<AudioClip> Clip;
            float Volume = 1.0f;  // the volume it starts with
        };
        std::string Name;
        std::vector<Layer> Layers; // of one length and sample rate (a warning is logged when they are not: they would drift apart)
        bool Loop = true;
        float StartTime = 0.0f;
    };

    class MusicPlayer
    {
    public:
        MusicPlayer() = default;
        ~MusicPlayer() = default; // (the voices belong to the engine: Stop them, or AudioEngine::StopGroup(Music))
        MusicPlayer(const MusicPlayer&) = delete;
        MusicPlayer& operator=(const MusicPlayer&) = delete;

        // Starts a piece; what plays fades out over the same time while it fades in (sin / cos: the loudness holds). 0: at once.
        // False when no layer could start.
        bool Play(const MusicPiece& piece, float fadeSeconds, uint64_t bus = kAudioBusMusic);
        void Stop(float fadeSeconds);

        // A layer's volume, now or over a time. False: the piece playing has no such layer.
        bool SetLayer(std::string_view name, float volume, float seconds);
        float GetLayer(std::string_view name) const;
        bool HasLayer(std::string_view name) const;

        // The music's own volume, on every layer (the Music bus is the player's setting; this is the game's).
        void SetVolume(float volume, float seconds = 0.0f);
        float GetVolume() const { return m_Volume; }

        void SetPaused(bool paused);
        bool IsPaused() const { return m_Paused; }
        void SetLoop(bool loop); // false: it ends with this round

        bool IsPlaying() const;              // (not one that is fading out)
        const std::string& Current() const;  // the piece's name, "" when nothing plays
        float GetTime() const;               // seconds into it

    private:
        struct Voice
        {
            std::string Name;
            AudioVoiceHandle Handle = 0;
            float Volume = 1.0f;
        };
        std::string m_Name;
        std::vector<Voice> m_Voices;
        float m_Volume = 1.0f;
        bool m_Paused = false;
    };
}
