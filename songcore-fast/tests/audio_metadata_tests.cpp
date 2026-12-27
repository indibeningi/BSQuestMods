#include "Utils/WavRiff.hpp"
#include "Utils/OggVorbis.hpp"
#include "Utils/BoundedFile.hpp"
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>
namespace fs = std::filesystem;
using namespace SongCore::Utils;
template<class T> float Unwrap(T result) {
    if constexpr (requires { result.has_value(); }) return result.has_value() ? *result : -1.0f;
    else return result;
}
float OggDuration(const fs::path& path) { return Unwrap(GetLengthFromOggVorbis(path)); }
void check(bool value, const char* text) { if (!value) throw std::runtime_error(text); }
void put(std::vector<unsigned char>& b, size_t pos, uint64_t n, unsigned count = 4) {
    for (unsigned i = 0; i < count; ++i) b.at(pos + i) = static_cast<unsigned char>(n >> (i * 8));
}
void tag(std::vector<unsigned char>& b, size_t pos, std::string_view s) { std::copy(s.begin(), s.end(), b.begin() + pos); }
void write(const fs::path& p, const std::vector<unsigned char>& b) { std::ofstream f(p, std::ios::binary); f.write(reinterpret_cast<const char*>(b.data()), b.size()); }
int main() {
    auto root = fs::temp_directory_path() / ("songcore-audio-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); } } cleanup{root};
    try {
        fs::create_directories(root);
        auto path = root / "audio";
        check(GetLengthFromWavRiff(path) < 0 && OggDuration(path) < 0, "missing file accepted");
        std::vector<unsigned char> wav(44 + 48000 * 4);
        tag(wav, 0, "RIFF"); put(wav, 4, wav.size() - 8); tag(wav, 8, "WAVEfmt "); put(wav, 16, 16);
        put(wav, 20, 1, 2); put(wav, 22, 2, 2); put(wav, 24, 48000); put(wav, 28, 192000); put(wav, 32, 4, 2); put(wav, 34, 16, 2);
        tag(wav, 36, "data"); put(wav, 40, wav.size() - 44); write(path, wav);
        check(GetLengthFromWavRiff(path) == 1, "valid WAV duration changed");
        auto chunked = wav; chunked.insert(chunked.begin() + 36, {'J','U','N','K',1,0,0,0,42,0}); put(chunked, 4, chunked.size() - 8); write(path, chunked);
        check(GetLengthFromWavRiff(path) == 1, "padded WAV metadata chunk rejected");
        for (auto offset : {22, 24, 28, 32, 34}) { auto bad = wav; put(bad, offset, 0, offset == 22 || offset >= 32 ? 2 : 4); write(path, bad); check(GetLengthFromWavRiff(path) < 0, "zero WAV divisor accepted"); }
        for (size_t n = 0; n < 60; ++n) { write(path, {wav.begin(), wav.begin() + n}); check(GetLengthFromWavRiff(path) < 0, "truncated WAV accepted"); }
        std::vector<unsigned char> ogg(58 + 28);
        tag(ogg, 0, "OggS"); ogg[5] = 2; put(ogg, 14, 123); ogg[26] = 1; ogg[27] = 30;
        ogg[28] = 1; tag(ogg, 29, "vorbis"); ogg[39] = 2; put(ogg, 40, 48000); ogg[57] = 1;
        tag(ogg, 58, "OggS"); ogg[63] = 4; put(ogg, 64, 96000, 8); put(ogg, 72, 123); ogg[84] = 1;
        write(path, ogg); check(OggDuration(path) == 2, "valid Ogg duration changed");
        for (size_t n = 0; n < ogg.size(); ++n) { write(path, {ogg.begin(), ogg.begin() + n}); check(OggDuration(path) < 0, "truncated Ogg accepted"); }
        auto bad = ogg; put(bad, 40, 0); write(path, bad); check(OggDuration(path) < 0, "zero Ogg rate accepted");
        bad = ogg; put(bad, 72, 456); write(path, bad); check(OggDuration(path) < 0, "foreign Ogg stream accepted");
        bad = ogg; put(bad, 64, UINT64_MAX, 8); write(path, bad); check(OggDuration(path) < 0, "negative Ogg granule accepted");
        // Opus granules use 48 kHz even with a different original input rate.
        std::vector<unsigned char> opus(47 + 28);
        tag(opus, 0, "OggS"); opus[5] = 2; put(opus, 14, 123); opus[26] = 1; opus[27] = 19;
        tag(opus, 28, "OpusHead"); opus[36] = 1; opus[37] = 2; put(opus, 38, 312, 2); put(opus, 40, 44100);
        tag(opus, 47, "OggS"); opus[52] = 4; put(opus, 53, 96312, 8); put(opus, 61, 123); opus[73] = 1;
        write(path, opus); check(OggDuration(path) == 2, "Opus granule/pre-skip duration incorrect");
        for (size_t n = 0; n < opus.size(); ++n) { write(path, {opus.begin(), opus.begin() + n}); check(OggDuration(path) < 0, "truncated Opus accepted"); }
        auto badOpus = opus; put(badOpus, 53, 311, 8); write(path, badOpus); check(OggDuration(path) < 0, "Opus negative effective granule accepted");
        badOpus = opus; badOpus[37] = 0; write(path, badOpus); check(OggDuration(path) < 0, "Opus zero channels accepted");
        auto excessiveChunks = wav;
        for (int i = 0; i < 1024; ++i) excessiveChunks.insert(excessiveChunks.begin() + 36, {'J','U','N','K',0,0,0,0});
        put(excessiveChunks, 4, excessiveChunks.size() - 8); write(path, excessiveChunks);
        check(GetLengthFromWavRiff(path) < 0, "Unbounded WAV chunk list accepted");
        write(path, ogg); bool rejected = false;
        try { ReadBoundedFile(path, 10); } catch (const std::runtime_error&) { rejected = true; }
        check(rejected && ReadBoundedFile(path, ogg.size()).size() == ogg.size(), "file size limit failed");
        std::mt19937 random(401453);
        for (int i = 0; i < 1000; ++i) {
            std::vector<unsigned char> data(random() % 1024); for (auto& b : data) b = static_cast<unsigned char>(random()); write(path, data);
            check(GetLengthFromWavRiff(path) < 0 && OggDuration(path) < 0, "random input accepted");
        }
        std::cout << "Audio metadata: valid, truncated, zero divisors, random input and bounded reads passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
