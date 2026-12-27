#include "Utils/WavRiff.hpp"
#include <array>
#include <cstdint>
#include <fstream>
#include <string_view>

namespace SongCore::Utils {
    float GetLengthFromWavRiff(std::filesystem::path const& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() < 12) return -1;
        const auto size = static_cast<uint64_t>(file.tellg());
        auto le = [](const unsigned char* p, unsigned n) {
            uint32_t value = 0;
            for (unsigned i = 0; i < n; ++i) value |= uint32_t(p[i]) << (8 * i);
            return value;
        };
        std::array<unsigned char, 16> bytes{};
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), 12)) return -1;
        auto tag = [&](size_t offset) { return std::string_view(reinterpret_cast<char*>(bytes.data() + offset), 4); };
        if (tag(0) != "RIFF" || tag(8) != "WAVE") return -1;
        const uint64_t end = uint64_t(le(bytes.data() + 4, 4)) + 8;
        if (end > size || end < 12) return -1;
        uint32_t rate = 0, align = 0;
        uint64_t dataSize = 0;
        bool hasData = false;
        unsigned chunks = 0;
        for (uint64_t pos = 12; pos < end;) {
            if (++chunks > 1024) return -1; // Bound metadata I/O on malformed chunk lists.
            if (end - pos < 8) return -1;
            file.seekg(static_cast<std::streamoff>(pos));
            if (!file.read(reinterpret_cast<char*>(bytes.data()), 8)) return -1;
            const auto kind = std::string(tag(0));
            const uint64_t length = le(bytes.data() + 4, 4);
            pos += 8;
            if (length > end - pos) return -1;
            if (kind == "fmt ") {
                if (length < 16 || !file.read(reinterpret_cast<char*>(bytes.data()), 16)) return -1;
                const auto format = le(bytes.data(), 2), channels = le(bytes.data() + 2, 2);
                const auto bits = le(bytes.data() + 14, 2);
                rate = le(bytes.data() + 4, 4);
                align = le(bytes.data() + 12, 2);
                if ((format != 1 && format != 3 && format != 0xfffe) || !channels || !rate || !bits || bits % 8 ||
                    align != channels * (bits / 8) || uint64_t(rate) * align != le(bytes.data() + 8, 4)) return -1;
            } else if (kind == "data") {
                dataSize += length;
                hasData = true;
            }
            pos += length + (length & 1);
            if (pos > end) return -1;
        }
        if (!rate || !align || !hasData || dataSize % align) return -1;
        return static_cast<float>(double(dataSize / align) / rate);
    }
}
