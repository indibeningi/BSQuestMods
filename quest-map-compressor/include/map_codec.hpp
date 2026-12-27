#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

// Zstandard with dictionaries compiled into the mod. A compressed map file keeps
// its original name; readers tell it apart by the frame magic, and the frame
// records which dictionary it needs.
namespace qmc::codec {
inline constexpr std::size_t maximumMapFile = 128 * 1024 * 1024;
inline constexpr int compressionLevel = 9;

bool isCompressed(std::string_view bytes) noexcept;
bool isCompressedFile(const std::filesystem::path& path);
// Size of a compressed file once expanded, read from its header.
std::uintmax_t plainSize(const std::filesystem::path& path);
// Uses the newest embedded dictionary.
std::string compress(std::string_view plain, int level = compressionLevel);
std::string decompress(std::string_view packed, std::size_t maximum = maximumMapFile);
// Whole file, decompressed when needed. This is what every consumer of map data uses.
std::string readMapFile(const std::filesystem::path& path, std::size_t maximum = maximumMapFile);
std::uint32_t currentDictionary() noexcept;
}
