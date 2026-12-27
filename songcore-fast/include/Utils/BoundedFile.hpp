#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace SongCore::Utils {
inline std::string ReadBoundedFile(const std::filesystem::path& path, size_t maximumBytes) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Cannot open file: " + path.string());
    const auto size = file.tellg();
    if (size < 0 || static_cast<uint64_t>(size) > maximumBytes) throw std::runtime_error("File exceeds size limit: " + path.string());
    std::string bytes(static_cast<size_t>(size), '\0');
    file.seekg(0);
    if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Incomplete file read: " + path.string());
    return bytes;
}
}
