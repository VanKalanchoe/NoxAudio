#include "NoxAudio/Voices.h"

namespace NoxAudio
{
    int32_t ChooseVoiceToSteal(const VoiceCandidate* voices, uint32_t count, int32_t newKey)
    {
        if (count == 0)
            return -1;
        // The lowest and the highest held notes (released ones are not kept); one held note is only "the lowest".
        int32_t low = -1, top = -1;
        for (uint32_t i = 0; i < count; ++i)
        {
            if (!voices[i].Held)
                continue;
            if (low < 0 || voices[i].Key < voices[low].Key)
                low = static_cast<int32_t>(i);
            if (top < 0 || voices[i].Key > voices[top].Key)
                top = static_cast<int32_t>(i);
        }
        if (top == low)
            top = -1;

        auto oldest = [&](auto&& usable) -> int32_t
        {
            int32_t best = -1;
            for (uint32_t i = 0; i < count; ++i)
                if (usable(i) && (best < 0 || voices[i].Started < voices[best].Started))
                    best = static_cast<int32_t>(i);
            return best;
        };
        const auto kept = [&](uint32_t i) { return static_cast<int32_t>(i) == low || static_cast<int32_t>(i) == top; };

        if (const int32_t same = oldest([&](uint32_t i) { return voices[i].Key == newKey; }); same >= 0)
            return same;
        if (const int32_t released = oldest([&](uint32_t i) { return !voices[i].Held && !kept(i); }); released >= 0)
            return released;
        if (const int32_t free = oldest([&](uint32_t i) { return !kept(i); }); free >= 0)
            return free;
        return top >= 0 ? top : low;
    }
}
