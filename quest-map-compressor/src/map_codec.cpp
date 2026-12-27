#include "map_codec.hpp"
#include "map_dictionaries.hpp"
#include <zstd.h>
#include <algorithm>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace qmc::codec {
namespace {
constexpr std::string_view magic{"\x28\xb5\x2f\xfd", 4};
void check(std::size_t result) {
    if (ZSTD_isError(result)) throw std::runtime_error(std::string("Zstandard: ") + ZSTD_getErrorName(result));
}
using DDict = std::unique_ptr<ZSTD_DDict, decltype(&ZSTD_freeDDict)>;
const std::map<unsigned, DDict>& decoders() {
    static const auto value = [] {
        std::map<unsigned, DDict> result;
        for (const auto& entry : embeddedDictionaries()) {
            const auto id = ZSTD_getDictID_fromDict(entry.data, entry.size);
            DDict dictionary(ZSTD_createDDict(entry.data, entry.size), ZSTD_freeDDict);
            if (!id || !dictionary || !result.emplace(id, std::move(dictionary)).second)
                throw std::runtime_error("Invalid or duplicate embedded dictionary");
        }
        return result;
    }();
    return value;
}
std::string readAll(const std::filesystem::path& path, std::size_t maximum) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Cannot open map file: " + path.string());
    const auto size = file.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > maximum)
        throw std::runtime_error("Map file exceeds size limit: " + path.string());
    std::string bytes(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("Incomplete map file read: " + path.string());
    return bytes;
}
}
bool isCompressed(std::string_view bytes) noexcept { return bytes.starts_with(magic); }
bool isCompressedFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    char head[4]{};
    return file.read(head, 4) && std::string_view(head, 4) == magic;
}
std::uintmax_t plainSize(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    char head[18]{};  // the largest Zstandard frame header
    file.read(head, sizeof(head));
    const auto size = ZSTD_getFrameContentSize(head, static_cast<std::size_t>(file.gcount()));
    if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN) throw std::runtime_error("Invalid compressed map file");
    return size;
}
std::uint32_t currentDictionary() noexcept {
    const auto all = embeddedDictionaries();
    return ZSTD_getDictID_fromDict(all.back().data, all.back().size);
}
std::string compress(std::string_view plain, int level) {
    if (plain.size() > maximumMapFile) throw std::runtime_error("Map file exceeds size limit");
    const auto entry = embeddedDictionaries().back();
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
    if (!context) throw std::bad_alloc();
    check(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, level));
    check(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1));
    check(ZSTD_CCtx_loadDictionary(context.get(), entry.data, entry.size));
    std::string packed(ZSTD_compressBound(plain.size()), '\0');
    const auto size = ZSTD_compress2(context.get(), packed.data(), packed.size(), plain.data(), plain.size());
    check(size);
    packed.resize(size);
    return packed;
}
std::string decompress(std::string_view packed, std::size_t maximum) {
    const auto content = ZSTD_getFrameContentSize(packed.data(), packed.size());
    if (content == ZSTD_CONTENTSIZE_ERROR || content == ZSTD_CONTENTSIZE_UNKNOWN || content > maximum)
        throw std::runtime_error("Invalid or oversized compressed map file");
    // Exactly one frame: trailing bytes would silently change the map hash.
    const auto frame = ZSTD_findFrameCompressedSize(packed.data(), packed.size());
    check(frame);
    if (frame != packed.size()) throw std::runtime_error("Unexpected data after compressed map file");
    const auto id = ZSTD_getDictID_fromFrame(packed.data(), packed.size());
    std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context(ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (!context) throw std::bad_alloc();
    std::string plain(static_cast<std::size_t>(content), '\0');
    std::size_t size;
    if (id) {
        const auto found = decoders().find(id);
        if (found == decoders().end())
            throw std::runtime_error("This map was compressed with a newer mod version (unknown dictionary)");
        size = ZSTD_decompress_usingDDict(context.get(), plain.data(), plain.size(), packed.data(), packed.size(), found->second.get());
    } else size = ZSTD_decompressDCtx(context.get(), plain.data(), plain.size(), packed.data(), packed.size());
    check(size);
    if (size != content) throw std::runtime_error("Truncated compressed map file");
    return plain;
}
std::string readMapFile(const std::filesystem::path& path, std::size_t maximum) {
    auto bytes = readAll(path, maximum);
    return isCompressed(bytes) ? decompress(bytes, maximum) : bytes;
}
}
