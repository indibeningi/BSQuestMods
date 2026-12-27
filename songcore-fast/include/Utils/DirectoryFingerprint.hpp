#pragma once
#include <filesystem>
#include <optional>
#include <chrono>
#if defined(__ANDROID__)
#include <sys/stat.h>
#endif

namespace SongCore::Utils {
inline std::optional<int> DirectoryFingerprint(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::directory_iterator it(path, ec), end;
    if (ec) return std::nullopt;
    int hash = 0;
    bool hasFile = false;
    while (it != end) {
#if defined(__ANDROID__)
        // Size, modification time and file type in one syscall instead of three.
        struct stat metadata;
        if (::stat(it->path().c_str(), &metadata) != 0) return std::nullopt;
        if (!S_ISDIR(metadata.st_mode)) {
            if (!S_ISREG(metadata.st_mode)) return std::nullopt;
            auto systemTime = std::chrono::sys_time<std::chrono::nanoseconds>(
                std::chrono::seconds(metadata.st_mtim.tv_sec) + std::chrono::nanoseconds(metadata.st_mtim.tv_nsec));
            const auto stamp = fs::file_time_type::clock::from_sys(systemTime);
            hash ^= static_cast<uintmax_t>(metadata.st_size) ^
                std::chrono::duration_cast<std::chrono::seconds>(stamp.time_since_epoch()).count();
            hasFile = true;
        }
#else
        if (!it->is_directory(ec)) {
            if (ec) return std::nullopt;
            const auto size = it->file_size(ec);
            if (ec) return std::nullopt;
            const auto stamp = it->last_write_time(ec);
            if (ec) return std::nullopt;
            hash ^= size ^ std::chrono::duration_cast<std::chrono::seconds>(stamp.time_since_epoch()).count();
            hasFile = true;
        }
#endif
        it.increment(ec);
        if (ec) return std::nullopt;
    }
    return hasFile ? std::optional<int>(hash) : std::nullopt;
}
}
