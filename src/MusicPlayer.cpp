#include "NoxAudio/MusicPlayer.h"

#include <algorithm>

#include "AudioLogInternal.h"
#include "NoxAudio/AudioEngine.h"

namespace NoxAudio
{
    bool MusicPlayer::Play(const MusicPiece& piece, float fadeSeconds, uint64_t bus)
    {
        const float fade = std::max(fadeSeconds, 0.0f);
        const Ref<AudioClip>* first = nullptr;
        for (const MusicPiece::Layer& layer : piece.Layers)
        {
            if (!layer.Clip)
                continue;
            if (first && ((*first)->GetFrameCount() != layer.Clip->GetFrameCount() || (*first)->GetSampleRate() != layer.Clip->GetSampleRate()))
                NOXAUDIO_WARN("Music: the layer '{}' of '{}' is not as long as the others ({:.3f} s, {:.3f} s): they will not stay in step", layer.Name,
                              piece.Name, layer.Clip->GetDuration(), (*first)->GetDuration());
            if (!first)
                first = &layer.Clip;
        }

        // One batch: the layers start on one frame, and the fade out runs over the same frames as the fade in.
        AudioEngine::BeginBatch();
        for (const Voice& voice : m_Voices)
            AudioEngine::Stop(voice.Handle, fade);
        m_Voices.clear();
        m_Name.clear();
        for (const MusicPiece::Layer& layer : piece.Layers)
        {
            if (!layer.Clip)
                continue;
            AudioPlayDesc desc;
            desc.Clip = layer.Clip;
            desc.Volume = layer.Volume * m_Volume;
            desc.Loop = piece.Loop;
            desc.Bus = bus;
            desc.Group = AudioVoiceGroup::Music;
            desc.StartTime = piece.StartTime;
            desc.FadeIn = fade;
            desc.FadeCurve = AudioFadeCurve::EqualPower;
            desc.KeepTime = true;
            desc.Sound.Priority = 100.0f; // (never the voice that gives way to an effect)
            const AudioVoiceHandle handle = AudioEngine::Play(desc);
            if (handle == 0)
                continue;
            if (m_Paused)
                AudioEngine::SetPaused(handle, true);
            m_Voices.push_back({ layer.Name, handle, layer.Volume });
        }
        AudioEngine::EndBatch();
        if (!m_Voices.empty())
            m_Name = piece.Name;
        return !m_Voices.empty();
    }

    void MusicPlayer::Stop(float fadeSeconds)
    {
        AudioEngine::BeginBatch();
        for (const Voice& voice : m_Voices)
            AudioEngine::Stop(voice.Handle, std::max(fadeSeconds, 0.0f));
        AudioEngine::EndBatch();
        m_Voices.clear();
        m_Name.clear();
    }

    bool MusicPlayer::SetLayer(std::string_view name, float volume, float seconds)
    {
        for (Voice& voice : m_Voices)
        {
            if (voice.Name != name)
                continue;
            voice.Volume = std::max(volume, 0.0f);
            AudioEngine::FadeTo(voice.Handle, voice.Volume * m_Volume, seconds);
            return true;
        }
        return false;
    }

    float MusicPlayer::GetLayer(std::string_view name) const
    {
        for (const Voice& voice : m_Voices)
            if (voice.Name == name)
                return voice.Volume;
        return 0.0f;
    }

    bool MusicPlayer::HasLayer(std::string_view name) const
    {
        return std::any_of(m_Voices.begin(), m_Voices.end(), [&](const Voice& voice) { return voice.Name == name; });
    }

    void MusicPlayer::SetVolume(float volume, float seconds)
    {
        m_Volume = std::max(volume, 0.0f);
        AudioEngine::BeginBatch();
        for (const Voice& voice : m_Voices)
            AudioEngine::FadeTo(voice.Handle, voice.Volume * m_Volume, seconds);
        AudioEngine::EndBatch();
    }

    void MusicPlayer::SetPaused(bool paused)
    {
        if (m_Paused == paused)
            return;
        m_Paused = paused;
        AudioEngine::BeginBatch();
        for (const Voice& voice : m_Voices)
            AudioEngine::SetPaused(voice.Handle, paused);
        AudioEngine::EndBatch();
    }

    void MusicPlayer::SetLoop(bool loop)
    {
        AudioEngine::BeginBatch();
        for (const Voice& voice : m_Voices)
            AudioEngine::SetLoop(voice.Handle, loop);
        AudioEngine::EndBatch();
    }

    bool MusicPlayer::IsPlaying() const
    {
        return std::any_of(m_Voices.begin(), m_Voices.end(), [](const Voice& voice) { return AudioEngine::IsPlaying(voice.Handle); });
    }

    const std::string& MusicPlayer::Current() const
    {
        static const std::string kNone;
        return IsPlaying() ? m_Name : kNone;
    }

    float MusicPlayer::GetTime() const
    {
        for (const Voice& voice : m_Voices)
            if (AudioEngine::IsPlaying(voice.Handle))
                return AudioEngine::GetPlaybackTime(voice.Handle);
        return 0.0f;
    }
}
