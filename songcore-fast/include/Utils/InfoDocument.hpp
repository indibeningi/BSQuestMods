#pragma once
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include "Utils/BoundedFile.hpp"

namespace SongCore::Utils {
// One immutable snapshot for version detection and both JSON deserializers.
struct InfoDocument {
    std::filesystem::path path;
    std::string bytes;
    explicit InfoDocument(const std::filesystem::path& directory, bool (*exists)(const std::filesystem::path&) = nullptr) {
        path = directory / "info.dat";
        if (!(exists ? exists(path) : std::filesystem::exists(path))) path = directory / "Info.dat";
        bytes = ReadBoundedFile(path, 16 * 1024 * 1024);
        if (bytes.starts_with("\xef\xbb\xbf")) bytes.erase(0, 3);
    }
};
}
