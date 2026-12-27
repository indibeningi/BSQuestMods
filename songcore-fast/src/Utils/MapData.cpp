#include "Utils/MapData.hpp"
#include "logging.hpp"
#include <dlfcn.h>
#include <atomic>
#include <cstring>
#include <fstream>

// Tells Quest Map Compressor that this SongCore hashes compressed maps correctly.
extern "C" __attribute__((visibility("default"))) int SongCoreFast_ReadsCompressedMaps() { return 1; }

namespace SongCore::Utils {
    namespace {
        using Sink = void (*)(void*, const char*, std::size_t);
        using Reader = int (*)(const char*, Sink, void*);

        Reader MapReader() {
            static std::atomic<Reader> reader{nullptr};
            if (auto found = reader.load()) return found;
            // Looked up on demand: the other mod may load after this one.
            void* library = dlopen("libquest-map-compressor.so", RTLD_NOW | RTLD_NOLOAD);
            if (!library) return nullptr;
            auto found = reinterpret_cast<Reader>(dlsym(library, "QMC_ReadMapFile"));
            dlclose(library);
            reader.store(found);
            return found;
        }
    }

    bool IsCompressedMapData(std::filesystem::path const& path) {
        std::ifstream file(path, std::ios::binary);
        unsigned char head[4]{};
        file.read(reinterpret_cast<char*>(head), sizeof(head));
        static constexpr unsigned char zstdMagic[4] = {0x28, 0xB5, 0x2F, 0xFD};
        return file.gcount() == sizeof(head) && std::memcmp(head, zstdMagic, sizeof(head)) == 0;
    }

    std::optional<std::string> ReadCompressedMapData(std::filesystem::path const& path) {
        auto reader = MapReader();
        if (!reader) {
            ERROR("Compressed map data needs Quest Map Compressor: {}", path.string());
            return std::nullopt;
        }
        std::string text;
        const auto sink = [](void* context, const char* data, std::size_t size) {
            static_cast<std::string*>(context)->assign(data, size);
        };
        if (!reader(path.c_str(), sink, &text)) {
            ERROR("Cannot decompress map data: {}", path.string());
            return std::nullopt;
        }
        return text;
    }
}
