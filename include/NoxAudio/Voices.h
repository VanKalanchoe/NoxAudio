#pragma once

// Polyphony: how many notes an instrument plays at once and which sounding note gives way when there are more.
// Shared by the Instrument node (live, a Notes wire) and RenderSong (a song's tracks, offline), so both choose the same way.

#include <cstdint>

namespace NoxAudio
{
    // Poly: every note gets its own voice, up to Voices at once.
    // Mono: one voice; each note starts it again (a new attack), the note before it fades out quickly.
    // Legato: one voice; a note that starts while another is held glides the held voice to its key without a new attack
    //         (no Note On, the envelope keeps going); a note after a gap starts the voice again, as Mono.
    enum class VoiceMode : uint8_t
    {
        Poly = 0,
        Mono,
        Legato
    };

    inline constexpr int32_t kDefaultVoices = 8;
    inline constexpr int32_t kMaxVoices = 32;
    // A stolen voice is faded out over this long (from the frame the new note starts), so it never clicks.
    inline constexpr float kStealFadeSeconds = 0.005f;

    inline const char* VoiceModeName(VoiceMode mode)
    {
        switch (mode)
        {
        case VoiceMode::Mono: return "Mono";
        case VoiceMode::Legato: return "Legato";
        default: return "Poly";
        }
    }

    // A sounding voice, as the stealing choice sees it.
    struct VoiceCandidate
    {
        int32_t Key = 60;
        bool Held = true;       // its note has not ended yet (no Note Off): a finger on the key
        uint64_t Started = 0;   // when its note started (any increasing count): lower is older
    };

    // Which of `count` sounding voices a new note on `newKey` takes over (its index), in the order of JUCE's
    // Synthesiser::findVoiceToSteal: the oldest voice already playing the same key; else the oldest released voice (ringing out
    // after its Note Off); else the oldest voice that is not the lowest or the highest held note (those two are kept while
    // anything else can go: the bass and the melody); else the highest held note (the lowest goes last). With one held note
    // only, that note is the lowest. -1 when count is 0.
    int32_t ChooseVoiceToSteal(const VoiceCandidate* voices, uint32_t count, int32_t newKey);
}
