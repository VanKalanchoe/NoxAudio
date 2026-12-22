// A FLAC encoder (RFC 9639): 4096-sample blocks, the best of the four stereo decorrelations, fixed and linear predictors (Levinson-
// Durbin, up to order 10), partitioned Rice coding. 16 bits.

#include "NoxAudio/AudioFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include "NoxAudio/Music.h"

namespace NoxAudio
{
    namespace
    {
        constexpr uint32_t kFlacBlock = 4096;
        constexpr int kMaxOrder = 10;
        constexpr int kPrecision = 14; // bits of a quantized predictor coefficient

        class BitWriter
        {
        public:
            std::vector<uint8_t> Bytes;
            void Write(uint64_t value, int bits)
            {
                while (bits > 0)
                {
                    const int take = std::min(bits, 8 - m_Used);
                    m_Current = static_cast<uint8_t>((m_Current << take) | ((value >> (bits - take)) & ((1u << take) - 1u)));
                    m_Used += take;
                    bits -= take;
                    if (m_Used == 8)
                    {
                        Bytes.push_back(m_Current);
                        m_Current = 0;
                        m_Used = 0;
                    }
                }
            }
            void WriteUnary(uint32_t zeros)
            {
                for (; zeros >= 32; zeros -= 32)
                    Write(0, 32);
                Write(1, static_cast<int>(zeros) + 1);
            }
            void Align()
            {
                if (m_Used)
                    Write(0, 8 - m_Used);
            }

        private:
            uint8_t m_Current = 0;
            int m_Used = 0;
        };

        uint8_t Crc8(const uint8_t* data, size_t size)
        {
            uint8_t crc = 0;
            for (size_t i = 0; i < size; ++i)
            {
                crc ^= data[i];
                for (int bit = 0; bit < 8; ++bit)
                    crc = static_cast<uint8_t>(crc & 0x80 ? (crc << 1) ^ 0x07 : crc << 1);
            }
            return crc;
        }
        uint16_t Crc16(const uint8_t* data, size_t size)
        {
            static const std::array<uint16_t, 256> table = []
            {
                std::array<uint16_t, 256> t{};
                for (uint32_t i = 0; i < 256; ++i)
                {
                    uint16_t crc = static_cast<uint16_t>(i << 8);
                    for (int bit = 0; bit < 8; ++bit)
                        crc = static_cast<uint16_t>(crc & 0x8000 ? (crc << 1) ^ 0x8005 : crc << 1);
                    t[i] = crc;
                }
                return t;
            }();
            uint16_t crc = 0;
            for (size_t i = 0; i < size; ++i)
                crc = static_cast<uint16_t>((crc << 8) ^ table[(crc >> 8) ^ data[i]]);
            return crc;
        }

        uint32_t ZigZag(int64_t value) { return static_cast<uint32_t>(value >= 0 ? value << 1 : ((-value) << 1) - 1); }

        // One channel of one block, coded the cheapest way found.
        struct Subframe
        {
            enum Kind { Constant, Verbatim, Fixed, Linear } Type = Verbatim;
            int Order = 0;
            int Shift = 0;
            std::array<int32_t, kMaxOrder> Coefficients{};
            int PartitionOrder = 0;
            std::vector<uint8_t> Rice;
            std::vector<int64_t> Residual;
            uint64_t Bits = 0;
        };

        // The Rice parameters and partition order that take the fewest bits; false when a residual does not fit 32 bits.
        bool PlanResidual(Subframe& frame, uint32_t count)
        {
            std::vector<uint32_t> values(frame.Residual.size());
            for (size_t i = 0; i < values.size(); ++i)
            {
                if (std::llabs(frame.Residual[i]) > 0x3fffffff)
                    return false;
                values[i] = ZigZag(frame.Residual[i]);
            }
            uint64_t best = UINT64_MAX;
            for (int order = 0; order <= 6; ++order)
            {
                const uint32_t partitions = 1u << order;
                if (count % partitions || count / partitions <= static_cast<uint32_t>(frame.Order))
                    break;
                std::vector<uint8_t> rice(partitions);
                uint64_t bits = 6;
                size_t at = 0;
                for (uint32_t p = 0; p < partitions; ++p)
                {
                    const size_t length = count / partitions - (p == 0 ? frame.Order : 0);
                    uint64_t sum = 0;
                    for (size_t i = 0; i < length; ++i)
                        sum += values[at + i];
                    int guess = 0;
                    while (guess < 14 && (static_cast<uint64_t>(length) << (guess + 1)) <= sum)
                        ++guess;
                    uint64_t cheapest = UINT64_MAX;
                    for (int k = std::max(guess - 1, 0); k <= std::min(guess + 1, 14); ++k)
                    {
                        uint64_t cost = 4;
                        for (size_t i = 0; i < length; ++i)
                            cost += (values[at + i] >> k) + 1 + static_cast<uint64_t>(k);
                        if (cost < cheapest)
                        {
                            cheapest = cost;
                            rice[p] = static_cast<uint8_t>(k);
                        }
                    }
                    bits += cheapest;
                    at += length;
                }
                if (bits < best)
                {
                    best = bits;
                    frame.PartitionOrder = order;
                    frame.Rice = std::move(rice);
                }
            }
            frame.Bits += best;
            return best != UINT64_MAX;
        }

        Subframe PlanSubframe(const std::vector<int32_t>& samples, int bits)
        {
            const uint32_t count = static_cast<uint32_t>(samples.size());
            Subframe best;
            best.Bits = 8 + static_cast<uint64_t>(count) * static_cast<uint64_t>(bits);
            if (std::all_of(samples.begin(), samples.end(), [&](int32_t s) { return s == samples[0]; }))
            {
                best.Type = Subframe::Constant;
                best.Bits = 8 + static_cast<uint64_t>(bits);
                return best;
            }
            auto consider = [&](Subframe&& candidate)
            {
                if (PlanResidual(candidate, count) && candidate.Bits < best.Bits)
                    best = std::move(candidate);
            };
            for (int order = 0; order <= 4 && static_cast<uint32_t>(order) < count; ++order)
            {
                Subframe fixed;
                fixed.Type = Subframe::Fixed;
                fixed.Order = order;
                fixed.Bits = 8 + static_cast<uint64_t>(order * bits);
                fixed.Residual.reserve(count - order);
                for (uint32_t i = order; i < count; ++i)
                {
                    const int64_t a = samples[i], b = order > 0 ? samples[i - 1] : 0, c = order > 1 ? samples[i - 2] : 0;
                    const int64_t d = order > 2 ? samples[i - 3] : 0, e = order > 3 ? samples[i - 4] : 0;
                    const int64_t r[5] = { a, a - b, a - 2 * b + c, a - 3 * b + 3 * c - d, a - 4 * b + 6 * c - 4 * d + e };
                    fixed.Residual.push_back(r[order]);
                }
                consider(std::move(fixed));
            }
            if (count > 64)
            {
                // Autocorrelation of the windowed block, then Levinson-Durbin.
                std::vector<double> windowed(count);
                for (uint32_t i = 0; i < count; ++i)
                {
                    const double x = (2.0 * i - (count - 1.0)) / (count + 1.0);
                    windowed[i] = samples[i] * (1.0 - x * x); // (Welch)
                }
                std::array<double, kMaxOrder + 1> r{};
                for (int lag = 0; lag <= kMaxOrder; ++lag)
                    for (uint32_t i = static_cast<uint32_t>(lag); i < count; ++i)
                        r[lag] += windowed[i] * windowed[i - lag];
                std::array<double, kMaxOrder> a{};
                double error = r[0] * (1.0 + 1e-9) + 1e-9;
                for (int order = 1; order <= kMaxOrder; ++order)
                {
                    double k = r[order];
                    for (int j = 0; j < order - 1; ++j)
                        k -= a[j] * r[order - 1 - j];
                    k /= error;
                    std::array<double, kMaxOrder> next = a;
                    next[order - 1] = k;
                    for (int j = 0; j < order - 1; ++j)
                        next[j] = a[j] - k * a[order - 2 - j];
                    a = next;
                    error *= 1.0 - k * k;
                    if (!(error > 0.0))
                        break;
                    if (order != 2 && order != 4 && order != 6 && order != 8 && order != 10)
                        continue;
                    double largest = 0.0;
                    for (int j = 0; j < order; ++j)
                        largest = std::max(largest, std::abs(a[j]));
                    if (largest <= 0.0)
                        continue;
                    int exponent = 0;
                    std::frexp(largest, &exponent);
                    Subframe linear;
                    linear.Type = Subframe::Linear;
                    linear.Order = order;
                    linear.Shift = std::clamp(kPrecision - 1 - exponent, 0, 15);
                    double carry = 0.0;
                    const int limit = (1 << (kPrecision - 1)) - 1;
                    for (int j = 0; j < order; ++j)
                    {
                        const double exact = a[j] * std::ldexp(1.0, linear.Shift) + carry;
                        linear.Coefficients[j] = std::clamp(static_cast<int32_t>(std::lround(exact)), -limit, limit);
                        carry = exact - linear.Coefficients[j];
                    }
                    linear.Bits = 8 + static_cast<uint64_t>(order * bits) + 4 + 5 + static_cast<uint64_t>(order * kPrecision);
                    linear.Residual.reserve(count - order);
                    for (uint32_t i = order; i < count; ++i)
                    {
                        int64_t predicted = 0;
                        for (int j = 0; j < order; ++j)
                            predicted += static_cast<int64_t>(linear.Coefficients[j]) * samples[i - 1 - j];
                        linear.Residual.push_back(samples[i] - (predicted >> linear.Shift));
                    }
                    consider(std::move(linear));
                }
            }
            return best;
        }

        void WriteSigned(BitWriter& out, int64_t value, int bits) { out.Write(static_cast<uint64_t>(value) & ((1ull << bits) - 1ull), bits); }

        void WriteSubframe(BitWriter& out, const Subframe& frame, const std::vector<int32_t>& samples, int bits)
        {
            const uint32_t code = frame.Type == Subframe::Constant ? 0u : frame.Type == Subframe::Verbatim ? 1u
                                : frame.Type == Subframe::Fixed ? 8u + frame.Order : 32u + frame.Order - 1u;
            out.Write(code << 1, 8); // (a zero, the type, no wasted bits)
            if (frame.Type == Subframe::Constant)
            {
                WriteSigned(out, samples[0], bits);
                return;
            }
            if (frame.Type == Subframe::Verbatim)
            {
                for (int32_t sample : samples)
                    WriteSigned(out, sample, bits);
                return;
            }
            for (int i = 0; i < frame.Order; ++i)
                WriteSigned(out, samples[i], bits);
            if (frame.Type == Subframe::Linear)
            {
                out.Write(kPrecision - 1, 4);
                WriteSigned(out, frame.Shift, 5);
                for (int i = 0; i < frame.Order; ++i)
                    WriteSigned(out, frame.Coefficients[i], kPrecision);
            }
            out.Write(0, 2); // Rice, 4-bit parameters
            out.Write(static_cast<uint64_t>(frame.PartitionOrder), 4);
            size_t at = 0;
            const size_t partitions = size_t(1) << frame.PartitionOrder;
            for (size_t p = 0; p < partitions; ++p)
            {
                const size_t length = samples.size() / partitions - (p == 0 ? frame.Order : 0);
                const int k = frame.Rice[p];
                out.Write(static_cast<uint64_t>(k), 4);
                for (size_t i = 0; i < length; ++i)
                {
                    const uint32_t value = ZigZag(frame.Residual[at + i]);
                    out.WriteUnary(value >> k);
                    if (k)
                        out.Write(value & ((1u << k) - 1u), k);
                }
                at += length;
            }
        }
    }

    std::vector<uint8_t> EncodeFlac16(const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate)
    {
        channels = std::clamp<uint32_t>(channels, 1, 2);
        const uint64_t frames = interleaved.size() / channels;
        BitWriter out;
        for (char c : { 'f', 'L', 'a', 'C' })
            out.Write(static_cast<uint8_t>(c), 8);
        // STREAMINFO, the last metadata block: block sizes, frame sizes unknown, rate, channels, 16 bits, length, no MD5.
        out.Write(1, 1);
        out.Write(0, 7);
        out.Write(34, 24);
        out.Write(kFlacBlock, 16);
        out.Write(kFlacBlock, 16);
        out.Write(0, 24);
        out.Write(0, 24);
        out.Write(sampleRate, 20);
        out.Write(channels - 1, 3);
        out.Write(16 - 1, 5);
        out.Write(frames, 36);
        out.Write(0, 64);
        out.Write(0, 64);

        std::array<std::vector<int32_t>, 4> signals; // left (or mono), right, side, mid
        for (uint64_t start = 0, number = 0; start < frames; start += kFlacBlock, ++number)
        {
            const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(kFlacBlock, frames - start));
            for (auto& signal : signals)
                signal.resize(count);
            for (uint32_t i = 0; i < count; ++i)
            {
                auto sample = [&](uint32_t c) { return static_cast<int32_t>(std::lround(std::clamp(interleaved[(start + i) * channels + c], -1.0f, 1.0f) * 32767.0f)); };
                signals[0][i] = sample(0);
                if (channels == 2)
                {
                    signals[1][i] = sample(1);
                    signals[2][i] = signals[0][i] - signals[1][i];
                    signals[3][i] = (signals[0][i] + signals[1][i]) >> 1;
                }
            }
            std::array<Subframe, 4> plans;
            plans[0] = PlanSubframe(signals[0], 16);
            uint32_t assignment = channels - 1;
            int first = 0, second = 1;
            if (channels == 2)
            {
                plans[1] = PlanSubframe(signals[1], 16);
                plans[2] = PlanSubframe(signals[2], 17);
                plans[3] = PlanSubframe(signals[3], 16);
                const uint64_t costs[4] = { plans[0].Bits + plans[1].Bits, plans[0].Bits + plans[2].Bits, plans[2].Bits + plans[1].Bits, plans[3].Bits + plans[2].Bits };
                const int best = static_cast<int>(std::min_element(costs, costs + 4) - costs);
                constexpr int kPairs[4][2] = { { 0, 1 }, { 0, 2 }, { 2, 1 }, { 3, 2 } };
                first = kPairs[best][0];
                second = kPairs[best][1];
                assignment = best == 0 ? 1u : 7u + static_cast<uint32_t>(best);
            }
            const size_t header = out.Bytes.size();
            out.Write(0x3ffe, 14);
            out.Write(0, 2);           // (fixed block size)
            out.Write(count == kFlacBlock ? 12 : 7, 4); // 4096, or 16 bits at the header's end
            out.Write(0, 4);           // the rate: STREAMINFO's
            out.Write(assignment, 4);
            out.Write(4, 3);           // 16 bits
            out.Write(0, 1);
            if (number < 0x80)
                out.Write(number, 8);
            else if (number < 0x800)
            {
                out.Write(0xc0 | (number >> 6), 8);
                out.Write(0x80 | (number & 0x3f), 8);
            }
            else
            {
                out.Write(0xe0 | ((number >> 12) & 0x0f), 8); // (up to 65536 blocks: 93 minutes at 48 kHz)
                out.Write(0x80 | ((number >> 6) & 0x3f), 8);
                out.Write(0x80 | (number & 0x3f), 8);
            }
            if (count != kFlacBlock)
                out.Write(count - 1, 16);
            out.Write(Crc8(out.Bytes.data() + header, out.Bytes.size() - header), 8);
            WriteSubframe(out, plans[first], signals[first], first == 2 ? 17 : 16);
            if (channels == 2)
                WriteSubframe(out, plans[second], signals[second], second == 2 ? 17 : 16);
            out.Align();
            out.Write(Crc16(out.Bytes.data() + header, out.Bytes.size() - header), 16);
        }
        return std::move(out.Bytes);
    }

    bool WriteFlac16(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, std::string& outError)
    {
        if (channels < 1 || channels > 2 || interleaved.size() / std::max(channels, 1u) > 65536ull * kFlacBlock)
        {
            outError = "FLAC files are written with 1 or 2 channels and up to 90 minutes.";
            return false;
        }
        const std::vector<uint8_t> bytes = EncodeFlac16(interleaved, channels, sampleRate);
        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!file)
        {
            outError = "Cannot write " + path.string();
            return false;
        }
        return true;
    }

    bool WriteAudioFile(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, std::string& outError)
    {
        const std::string extension = path.extension().string();
        if (extension == ".flac")
            return WriteFlac16(path, interleaved, channels, sampleRate, outError);
        if (extension == ".wav")
            return WriteWav16(path, interleaved, channels, sampleRate, outError);
        outError = "Sound files are written as .wav or .flac, not '" + extension + "'.";
        return false;
    }

    bool WriteAudioFileIfChanged(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate, bool& outChanged,
                                 std::string& outError)
    {
        outChanged = false;
        std::filesystem::path fresh = path;
        fresh.replace_extension(".new");
        fresh += path.extension();
        if (!WriteAudioFile(fresh, interleaved, channels, sampleRate, outError))
            return false;
        auto bytes = [](const std::filesystem::path& file)
        {
            std::ifstream in(file, std::ios::binary);
            return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        std::error_code code;
        if (std::filesystem::exists(path, code) && bytes(path) == bytes(fresh))
        {
            std::filesystem::remove(fresh, code);
            return true;
        }
        std::filesystem::rename(fresh, path, code);
        if (code)
        {
            const std::u8string name = path.filename().u8string();
            outError = std::string(name.begin(), name.end()) + " cannot be replaced (" + code.message() + ")";
            std::filesystem::remove(fresh, code);
            return false;
        }
        outChanged = true;
        return true;
    }
}
