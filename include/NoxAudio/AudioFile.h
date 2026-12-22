#pragma once

// Writing sound files. (AudioClip reads them: WAV, FLAC, Ogg Vorbis, MP3.)

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace NoxAudio
{
    // 16-bit FLAC (RFC 9639): lossless and exactly as many samples as given, so a loop stays seamless, at about half a WAV's size.
    // Interleaved samples, 1 or 2 channels, clipped to -1..1.
    bool WriteFlac16(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate,
                     std::string& outError);
    std::vector<uint8_t> EncodeFlac16(const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate);

    // By the path's extension: .wav (WriteWav16, Music.h) or .flac.
    bool WriteAudioFile(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate,
                        std::string& outError);

    // WriteAudioFile, but the file there stays untouched when it already has the same bytes (outChanged false), and is replaced in one
    // step when not.
    bool WriteAudioFileIfChanged(const std::filesystem::path& path, const std::vector<float>& interleaved, uint32_t channels, uint32_t sampleRate,
                                 bool& outChanged, std::string& outError);
}
