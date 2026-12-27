#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace PlaylistCore::Files {
inline std::string ReadText(const std::filesystem::path& path, size_t maximum = 32 * 1024 * 1024) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Cannot open playlist");
    const auto length = file.tellg();
    if (length < 0 || static_cast<uint64_t>(length) > maximum) throw std::runtime_error("Playlist exceeds size limit");
    std::string text(static_cast<size_t>(length), '\0');
    file.seekg(0);
    if (!file.read(text.data(), text.size())) throw std::runtime_error("Incomplete playlist read");
    if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
    return text;
}
inline bool WriteAtomic(const std::filesystem::path& path, std::string_view text) noexcept {
    try {
        static std::mutex writeMutex;
        std::lock_guard lock(writeMutex);
        static std::atomic<uint64_t> sequence{0};
        auto temporary = path;
        temporary += ".tmp-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(sequence++);
        struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code ec; std::filesystem::remove(path, ec); } } cleanup{temporary};
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file || !file.write(text.data(), text.size())) return false;
        file.flush();
        if (!file) return false;
        file.close();
        if (file.fail()) return false;
#ifdef _WIN32
        return MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
        // The data must reach storage before the name moves, or a power cut can leave an empty playlist.
        const int descriptor = ::open(temporary.c_str(), O_WRONLY);
        if (descriptor < 0) return false;
        const bool synced = ::fsync(descriptor) == 0;
        ::close(descriptor);
        if (!synced) return false;
        return std::rename(temporary.c_str(), path.c_str()) == 0;
#endif
    } catch (...) { return false; }
}
}
