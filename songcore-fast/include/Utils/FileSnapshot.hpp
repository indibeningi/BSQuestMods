#pragma once
#include <filesystem>
#include <unordered_map>
#include <optional>
#include <span>
#include <string>
#include <chrono>
#include <cstdint>
#include <cstdio>
#if defined(__ANDROID__)
#include <sys/stat.h>
#endif

namespace SongCore::Utils {
// Lifetime: one map load only. Missing/error results are cached too. Never used
// to skip opening the actual files when hashing or reading map content.
class FileSnapshot {

    struct Metadata {
        bool exists = false, regular = false, directory = false;
        uintmax_t size = 0;
        std::filesystem::file_time_type stamp{};
    };
    std::filesystem::path root;
    std::unordered_map<std::filesystem::path, Metadata> files;
    bool complete = true;
    int legacy = 0;
    bool hasFile = false;
    Metadata Read(const std::filesystem::path& path) {
        ++queries;
        Metadata m;
#if defined(__ANDROID__)
        struct stat st;
        if (::stat(path.c_str(), &st)) return m;
        m.exists = true; m.directory = S_ISDIR(st.st_mode); m.regular = S_ISREG(st.st_mode);
        m.size = m.regular ? st.st_size : 0;
        const auto time = std::chrono::sys_time<std::chrono::nanoseconds>(
            std::chrono::seconds(st.st_mtim.tv_sec) + std::chrono::nanoseconds(st.st_mtim.tv_nsec));
        m.stamp = std::filesystem::file_time_type::clock::from_sys(time);
#else
        std::error_code ec;
        auto status = std::filesystem::status(path, ec);
        if (ec || !std::filesystem::exists(status)) return m;
        m.exists = true; m.directory = std::filesystem::is_directory(status); m.regular = std::filesystem::is_regular_file(status);
        if (m.regular) { m.size = std::filesystem::file_size(path, ec); if (ec) return {}; }
        m.stamp = std::filesystem::last_write_time(path, ec);
        if (ec) return {};
#endif
        return m;
    }
    const Metadata& Get(const std::filesystem::path& path) {
        auto key = path.lexically_normal();
        auto found = files.find(key);
        if (found != files.end()) return found->second;
        return files.emplace(key, Read(key)).first->second;
    }
public:
    size_t queries = 0;
    explicit FileSnapshot(const std::filesystem::path& directory) : root(directory) {
        std::error_code ec;
        std::filesystem::directory_iterator it(root, ec), end;
        if (ec) { complete = false; return; }
        for (; it != end; it.increment(ec)) {
            if (ec) break;
            auto m = Read(it->path());
            files.emplace(it->path().lexically_normal(), m);
            if (!m.exists) complete = false;
            else if (!m.directory) {
                if (!m.regular) complete = false;
                hasFile = true;
                legacy ^= m.size ^ std::chrono::duration_cast<std::chrono::seconds>(m.stamp.time_since_epoch()).count();
            }
        }
        if (ec) complete = false;
    }
    bool Exists(const std::filesystem::path& path) { return Get(path).exists; }
    bool LegacyCovers(std::span<const std::filesystem::path> dependencies) const {
        for (const auto& path : dependencies) if (path.lexically_normal().parent_path() != root.lexically_normal()) return false;
        return true;
    }
    std::optional<int> LegacyHash() const { return complete && hasFile ? std::optional<int>(legacy) : std::nullopt; }
    std::optional<std::string> Fingerprint(std::span<const std::filesystem::path> dependencies) {
        uint64_t hash = 14695981039346656037ULL;
        auto byte = [&](unsigned char b) { hash ^= b; hash *= 1099511628211ULL; };
        auto integer = [&](uint64_t value) { for (int i = 0; i < 8; ++i) { byte(value & 255); value >>= 8; } };
        for (const auto& path : dependencies) {
            const auto& m = Get(path);
            if (!m.exists || !m.regular) return std::nullopt;
            auto name = path.lexically_normal().generic_string();
            integer(name.size()); for (unsigned char c : name) byte(c);
            integer(m.size);
            auto seconds = std::chrono::floor<std::chrono::seconds>(m.stamp.time_since_epoch());
            auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(m.stamp.time_since_epoch() - seconds);
            integer(static_cast<uint64_t>(seconds.count())); integer(static_cast<uint64_t>(nanos.count()));
        }
        char text[32]; std::snprintf(text, sizeof(text), "files-v1:%016llx", static_cast<unsigned long long>(hash));
        return std::string(text);
    }
};
}

