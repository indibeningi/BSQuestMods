#pragma once
#include <filesystem>
#include <optional>
#include <string>

// Quest Map Compressor can store beatmap, lightshow and audio-data files with
// Zstandard. Hashes and parsers must see the original bytes, which that mod
// provides through an exported reader.
namespace SongCore::Utils {
    bool IsCompressedMapData(std::filesystem::path const& path);
    // Empty when the mod is missing or the file cannot be decompressed.
    std::optional<std::string> ReadCompressedMapData(std::filesystem::path const& path);
}
