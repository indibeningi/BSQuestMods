#pragma once
#include <vorbis/vorbisfile.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace qmc {
// An Ogg Vorbis file that only exists in memory (a downloaded original). The
// bytes must outlive it, and it must not be moved: libvorbisfile keeps `this`.
class MemoryVorbis {
public:
    OggVorbis_File file{};
    explicit MemoryVorbis(std::span<const std::uint8_t> bytes) : data(bytes) {
        const ov_callbacks callbacks{read, seek, nullptr, tell};
        if (ov_open_callbacks(this, &file, nullptr, 0, callbacks) != 0)
            throw std::runtime_error("Downloaded song is not a valid Ogg Vorbis stream");
    }
    ~MemoryVorbis() { ov_clear(&file); }
    MemoryVorbis(const MemoryVorbis&) = delete;
    MemoryVorbis& operator=(const MemoryVorbis&) = delete;
private:
    std::span<const std::uint8_t> data;
    std::size_t offset = 0;
    static std::size_t read(void* target, std::size_t size, std::size_t count, void* opaque) {
        auto& self = *static_cast<MemoryVorbis*>(opaque);
        if (!size) return 0;
        const auto items = std::min(count, (self.data.size() - self.offset) / size);
        if (items) std::memcpy(target, self.data.data() + self.offset, items * size);
        self.offset += items * size;
        return items;
    }
    static int seek(void* opaque, ogg_int64_t position, int origin) {
        auto& self = *static_cast<MemoryVorbis*>(opaque);
        const auto base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<ogg_int64_t>(self.offset)
                                                                      : static_cast<ogg_int64_t>(self.data.size());
        const auto next = base + position;
        if (next < 0 || next > static_cast<ogg_int64_t>(self.data.size())) return -1;
        self.offset = static_cast<std::size_t>(next);
        return 0;
    }
    static long tell(void* opaque) { return static_cast<long>(static_cast<MemoryVorbis*>(opaque)->offset); }
};
}
