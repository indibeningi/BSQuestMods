#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>
#include <vector>

namespace SongCore::Utils {
    // Read only an identification packet and at most one maximum-sized Ogg page.
    // Supports both Vorbis and Opus; does not decode audio or walk the stream.
    inline float ReadOggDuration(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() < 47) return -1;
        const uint64_t size = static_cast<uint64_t>(file.tellg());
        auto le = [](const unsigned char* p, unsigned n) {
            uint64_t value = 0;
            for (unsigned i = 0; i < n; ++i) value |= uint64_t(p[i]) << (8 * i);
            return value;
        };
        auto tag = [](const unsigned char* p, size_t n) {
            return std::string_view(reinterpret_cast<const char*>(p), n);
        };
        std::array<unsigned char, 282> header{};
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(header.data()), 27) ||
            tag(header.data(), 4) != "OggS" || header[4] != 0 || header[5] != 2 || !header[26]) return -1;
        const auto serial = le(header.data() + 14, 4);
        const auto segments = header[26];
        if (!file.read(reinterpret_cast<char*>(header.data() + 27), segments) || header[27] < 19) return -1;
        std::array<unsigned char, 30> identification{};
        if (!file.read(reinterpret_cast<char*>(identification.data()), 19)) return -1;
        uint64_t rate = 0, preSkip = 0;
        if (tag(identification.data(), 8) == "OpusHead") {
            if (identification[8] > 15 || !identification[9]) return -1;
            if (identification[18] == 0 && identification[9] > 2) return -1;
            rate = 48000; // Opus granule positions always use 48 kHz, regardless of input rate.
            preSkip = le(identification.data() + 10, 2);
        } else {
            if (header[27] < 30 || !file.read(reinterpret_cast<char*>(identification.data() + 19), 11) ||
                identification[0] != 1 || tag(identification.data() + 1, 6) != "vorbis" ||
                le(identification.data() + 7, 4) != 0 || !identification[11] || !(identification[29] & 1)) return -1;
            rate = le(identification.data() + 12, 4);
        }
        if (!rate) return -1;
        std::vector<unsigned char> tail(static_cast<size_t>(std::min<uint64_t>(size, 65307)));
        file.seekg(static_cast<std::streamoff>(size - tail.size()));
        if (!file.read(reinterpret_cast<char*>(tail.data()), tail.size())) return -1;
        for (size_t pos = 0; pos + 27 <= tail.size(); ++pos) {
            const auto* page = tail.data() + pos;
            if (tag(page, 4) != "OggS" || page[4] != 0 || !(page[5] & 4) || le(page + 14, 4) != serial) continue;
            const size_t count = page[26];
            if (count > tail.size() - pos - 27) continue;
            size_t length = 27 + count;
            for (size_t i = 0; i < count; ++i) length += page[27 + i];
            if (length != tail.size() - pos) continue;
            const auto samples = le(page + 6, 8);
            if (samples > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) || samples < preSkip) return -1;
            return static_cast<float>(double(samples - preSkip) / rate);
        }
        return -1;
    }
}
