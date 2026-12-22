#include "NoxAudio/AudioAnalysis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

#include "NoxAudio/AudioDSP.h"

namespace NoxAudio
{
    namespace
    {
        constexpr double kPi = 3.14159265358979323846;

        // BS.1770's K weighting as two biquads for any sample rate (the standard lists 48 kHz only; these are the analog prototypes
        // behind its numbers, bilinear-transformed): a high shelf for the head, a high pass for the low end the ear discounts.
        struct Biquad64
        {
            double B0 = 1, B1 = 0, B2 = 0, A1 = 0, A2 = 0, Z1 = 0, Z2 = 0;
            double Process(double x)
            {
                const double y = B0 * x + Z1;
                Z1 = B1 * x - A1 * y + Z2;
                Z2 = B2 * x - A2 * y;
                return y;
            }
        };
        std::array<Biquad64, 2> KWeighting(double sampleRate)
        {
            std::array<Biquad64, 2> filters;
            {
                const double f = 1681.974450955533, gain = 3.999843853973347, q = 0.7071752369554196;
                const double k = std::tan(kPi * f / sampleRate);
                const double vh = std::pow(10.0, gain / 20.0), vb = std::pow(vh, 0.4996667741545416);
                const double a0 = 1.0 + k / q + k * k;
                filters[0].B0 = (vh + vb * k / q + k * k) / a0;
                filters[0].B1 = 2.0 * (k * k - vh) / a0;
                filters[0].B2 = (vh - vb * k / q + k * k) / a0;
                filters[0].A1 = 2.0 * (k * k - 1.0) / a0;
                filters[0].A2 = (1.0 - k / q + k * k) / a0;
            }
            {
                const double f = 38.13547087602444, q = 0.5003270373238773;
                const double k = std::tan(kPi * f / sampleRate);
                const double a0 = 1.0 + k / q + k * k;
                filters[1].B0 = 1.0;
                filters[1].B1 = -2.0;
                filters[1].B2 = 1.0;
                filters[1].A1 = 2.0 * (k * k - 1.0) / a0;
                filters[1].A2 = (1.0 - k / q + k * k) / a0;
            }
            return filters;
        }

        double Lufs(double power) { return power > 1e-12 ? -0.691 + 10.0 * std::log10(power) : -120.0; }
        float Db(double amplitude) { return amplitude > 1e-6 ? static_cast<float>(20.0 * std::log10(amplitude)) : -120.0f; }
    }

    AudioMeasurement MeasureAudio(const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate)
    {
        AudioMeasurement out;
        const size_t frames = channels ? samples.size() / channels : 0;
        if (frames == 0 || sampleRate == 0)
            return out;
        out.Seconds = static_cast<double>(frames) / sampleRate;

        // The K-weighted power, summed over the channels (a mono sound is played on both speakers: counted twice).
        std::vector<double> cumulative(frames + 1, 0.0);
        const double channelWeight = channels == 1 ? 2.0 : 1.0;
        double peak = 0.0, truePeak = 0.0, sumSquares = 0.0;
        double seamStep = 0.0, largestStep = 0.0;
        for (uint32_t c = 0; c < channels; ++c)
        {
            std::array<Biquad64, 2> filters = KWeighting(sampleRate);
            double mean = 0.0;
            for (size_t i = 0; i < frames; ++i)
            {
                const double x = samples[i * channels + c];
                const double weighted = filters[1].Process(filters[0].Process(x));
                cumulative[i + 1] += channelWeight * weighted * weighted;
                peak = std::max(peak, std::abs(x));
                sumSquares += x * x;
                mean += x;
            }
            mean /= static_cast<double>(frames);
            if (std::abs(mean) > std::abs(out.Dc))
                out.Dc = static_cast<float>(mean);
            auto at = [&](ptrdiff_t i) { return static_cast<double>(samples[static_cast<size_t>((i + 2 * static_cast<ptrdiff_t>(frames)) % static_cast<ptrdiff_t>(frames)) * channels + c]); };
            // True peak: a 12-tap windowed sinc at the three points between two samples.
            for (size_t i = 0; i < frames; ++i)
            {
                if (std::max(std::abs(at(i)), std::abs(at(i + 1))) < peak * 0.7)
                    continue; // (too quiet here to be the peak)
                for (int phase = 1; phase < 4; ++phase)
                {
                    const double t = phase * 0.25;
                    double value = 0.0;
                    for (int k = -5; k <= 6; ++k)
                    {
                        const double x = t - k;
                        const double sinc = std::sin(kPi * x) / (kPi * x);
                        value += at(static_cast<ptrdiff_t>(i) + k) * sinc * (0.5 + 0.5 * std::cos(kPi * x / 6.5));
                    }
                    truePeak = std::max(truePeak, std::abs(value));
                }
            }
            // The seam: how far each sample is from the straight line through the two before it.
            if (frames > 8)
            {
                auto step = [&](ptrdiff_t i) { return std::abs(at(i) - 2.0 * at(i - 1) + at(i - 2)); };
                for (size_t i = 2; i < frames; ++i)
                    largestStep = std::max(largestStep, step(static_cast<ptrdiff_t>(i)));
                seamStep = std::max({ seamStep, step(0), step(1) });
            }
            out.StartStep = std::max(out.StartStep, std::fabs(samples[c]));
            out.EndStep = std::max(out.EndStep, std::fabs(samples[(frames - 1) * channels + c]));
        }
        for (size_t i = 0; i < frames; ++i)
            cumulative[i + 1] += cumulative[i];
        out.PeakDb = Db(peak);
        out.TruePeakDb = Db(std::max(peak, truePeak));
        out.RmsDb = Db(std::sqrt(sumSquares / static_cast<double>(frames * channels)));
        out.LoopSeam = largestStep > 1e-9 ? static_cast<float>(seamStep / largestStep) : 0.0f;

        auto power = [&](size_t from, size_t length)
        {
            const size_t to = std::min(from + length, frames);
            return (cumulative[to] - cumulative[from]) / static_cast<double>(length);
        };
        // Integrated: 400 ms blocks every 100 ms; those under -70 LUFS and then those 10 LU under the rest's mean are left out.
        const size_t block = static_cast<size_t>(sampleRate * 0.4), hop = static_cast<size_t>(sampleRate * 0.1);
        if (frames >= block)
        {
            std::vector<double> powers;
            for (size_t start = 0; start + block <= frames; start += hop)
                powers.push_back(power(start, block));
            auto gatedMean = [&](double gate)
            {
                double sum = 0.0;
                size_t count = 0;
                for (double p : powers)
                    if (Lufs(p) > gate)
                    {
                        sum += p;
                        ++count;
                    }
                return count ? sum / static_cast<double>(count) : 0.0;
            };
            const double relative = Lufs(gatedMean(-70.0)) - 10.0;
            out.LoudnessLufs = static_cast<float>(Lufs(gatedMean(std::max(relative, -70.0))));
        }
        else
            out.LoudnessLufs = static_cast<float>(Lufs(power(0, block)));

        const size_t window = std::max<size_t>(sampleRate / 10, 1), step = std::max<size_t>(sampleRate / 100, 1);
        double loudest = 0.0;
        for (size_t start = 0; start < frames; start += step)
            loudest = std::max(loudest, power(start, window));
        out.EffectLoudnessLufs = static_cast<float>(Lufs(loudest));
        return out;
    }

    std::vector<float> MeasureOctaveBands(const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate)
    {
        std::vector<double> bands(10, 0.0);
        const size_t frames = channels ? samples.size() / channels : 0;
        constexpr uint32_t kSize = 8192;
        AudioDSP::FFT fft;
        fft.Init(kSize);
        std::vector<std::complex<float>> bins(kSize);
        size_t windows = 0;
        for (size_t start = 0; start == 0 || start + kSize / 2 < frames; start += kSize / 2, ++windows)
        {
            for (uint32_t i = 0; i < kSize; ++i)
            {
                float value = 0.0f;
                if (start + i < frames)
                    for (uint32_t c = 0; c < channels; ++c)
                        value += samples[(start + i) * channels + c] / static_cast<float>(channels);
                bins[i] = value * (0.5f - 0.5f * std::cos(AudioDSP::kTwoPi * static_cast<float>(i) / kSize));
            }
            fft.Forward(bins.data());
            for (uint32_t i = 1; i < kSize / 2; ++i)
            {
                const double octave = std::log2(static_cast<double>(i) * sampleRate / kSize / 31.5) + 0.5;
                if (octave >= 0.0 && octave < 10.0)
                    bands[static_cast<size_t>(octave)] += 2.0 * std::norm(bins[i]);
            }
        }
        std::vector<float> out;
        const double scale = 1.0 / (static_cast<double>(kSize) * kSize * 0.375 * static_cast<double>(std::max<size_t>(windows, 1)));
        for (double band : bands)
            out.push_back(static_cast<float>(10.0 * std::log10(std::max(band * scale, 1e-12))));
        return out;
    }

    std::vector<float> LimiterGain(const std::vector<float>& samples, uint32_t channels, uint32_t sampleRate, float ceilingDb, bool loop,
                                   float lookAheadSeconds, float releaseSeconds)
    {
        const size_t frames = channels ? samples.size() / channels : 0;
        std::vector<float> gain(frames, 1.0f);
        if (frames == 0)
            return gain;
        const float ceiling = AudioDSP::DbToLinear(ceilingDb);
        bool any = false;
        for (size_t i = 0; i < frames; ++i)
        {
            float peak = 0.0f;
            for (uint32_t c = 0; c < channels; ++c)
                peak = std::max(peak, std::fabs(samples[i * channels + c]));
            if (peak > ceiling)
            {
                gain[i] = ceiling / peak;
                any = true;
            }
        }
        if (!any)
            return gain;

        const size_t window = std::clamp<size_t>(static_cast<size_t>(lookAheadSeconds * static_cast<float>(sampleRate)), 1, std::max<size_t>(frames / 2, 1));
        auto wrap = [&](ptrdiff_t i) -> ptrdiff_t
        {
            const ptrdiff_t n = static_cast<ptrdiff_t>(frames);
            return loop ? ((i % n) + n) % n : i;
        };
        // The release first (backwards in time nothing changes: the gain only comes back up slowly after a peak) ...
        const float release = AudioDSP::SmoothingCoefficient(releaseSeconds, static_cast<float>(sampleRate));
        float held = 1.0f;
        for (int pass = 0; pass < (loop ? 2 : 1); ++pass) // (a loop's second pass starts as its first ended)
            for (size_t i = 0; i < frames; ++i)
            {
                held = std::min(gain[i], 1.0f - (1.0f - held) * release);
                gain[i] = held;
            }
        // ... then the smallest gain within the next `window` frames, averaged over the last `window`: at a peak every value in the
        // average is at most the gain it needs, so it is reached in time and nothing passes the ceiling.
        std::vector<float> lowest(frames);
        std::vector<ptrdiff_t> queue; // (indices of rising gains: the front is the smallest in the window)
        size_t front = 0;
        const ptrdiff_t n = static_cast<ptrdiff_t>(frames), w = static_cast<ptrdiff_t>(window);
        for (ptrdiff_t end = 0; end < n + w; ++end)
        {
            if (end < n || loop)
            {
                const float value = gain[static_cast<size_t>(wrap(end))];
                while (queue.size() > front && gain[static_cast<size_t>(wrap(queue.back()))] >= value)
                    queue.pop_back();
                queue.push_back(end);
            }
            const ptrdiff_t start = end - w + 1;
            if (start < 0)
                continue;
            while (front < queue.size() && queue[front] < start)
                ++front;
            if (start < n)
                lowest[static_cast<size_t>(start)] = front < queue.size() ? gain[static_cast<size_t>(wrap(queue[front]))] : 1.0f;
        }
        double sum = 0.0;
        auto low = [&](ptrdiff_t i) -> double { return i >= 0 || loop ? lowest[static_cast<size_t>(wrap(i))] : lowest[0]; };
        for (ptrdiff_t i = -w + 1; i < 0; ++i)
            sum += low(i);
        for (ptrdiff_t i = 0; i < n; ++i)
        {
            sum += low(i);
            gain[static_cast<size_t>(i)] = static_cast<float>(std::min(sum / static_cast<double>(w), 1.0));
            sum -= low(i - w + 1);
        }
        return gain;
    }

    float LimitPeaks(std::vector<float>& samples, uint32_t channels, uint32_t sampleRate, float ceilingDb, bool loop)
    {
        const std::vector<float> gain = LimiterGain(samples, channels, sampleRate, ceilingDb, loop);
        const float ceiling = AudioDSP::DbToLinear(ceilingDb);
        float lowest = 1.0f;
        for (size_t i = 0; i < gain.size(); ++i)
        {
            lowest = std::min(lowest, gain[i]);
            for (uint32_t c = 0; c < channels; ++c)
                samples[i * channels + c] = std::clamp(samples[i * channels + c] * gain[i], -ceiling, ceiling); // (rounding only)
        }
        return lowest < 1.0f ? -AudioDSP::LinearToDb(lowest) : 0.0f;
    }

    void ApplyGainDb(std::vector<float>& samples, float gainDb)
    {
        const float gain = AudioDSP::DbToLinear(gainDb);
        for (float& sample : samples)
            sample *= gain;
    }
}
