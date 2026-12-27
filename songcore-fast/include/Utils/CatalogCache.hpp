#pragma once
#include "Utils/FileSnapshot.hpp"
#include "Utils/SelectiveCache.hpp"
#include <memory>
#include <vector>
#include <algorithm>
#include <string_view>

namespace SongCore::Utils {
// This is only a catalogue hint. Playback always verifies the canonical SHA1.
inline std::string CatalogInfoFingerprint(std::string_view filename, std::string_view bytes) {
    uint64_t hash = 14695981039346656037ULL;
    auto append = [&](std::string_view text) { for (unsigned char c : text) { hash ^= c; hash *= 1099511628211ULL; } };
    append(filename); append(std::string_view("\0", 1)); append(bytes);
    char text[40]; std::snprintf(text, sizeof(text), "info-v1:%016llx", static_cast<unsigned long long>(hash));
    return text;
}
inline bool IsCanonicalHash(std::string_view hash) {
    return hash.size() == 40 && std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    });
}
inline bool MatchesLevelIdentity(std::string_view levelID, std::string_view hash) {
    if (!IsCanonicalHash(hash) || !levelID.starts_with("custom_level_")) return false;
    levelID.remove_prefix(13);
    if (levelID.ends_with(" WIP")) levelID.remove_suffix(4);
    return levelID.size() == hash.size() && std::equal(levelID.begin(), levelID.end(), hash.begin(), [](char a, char b) {
        auto upper = [](char c) { return c >= 'a' && c <= 'f' ? char(c - 'a' + 'A') : c; };
        return upper(a) == upper(b);
    });
}

// No directory enumeration or dependency stats until a cold/verified lookup.
// Shared by the production cache and the host regression tests.
struct CatalogCacheSession {
    std::filesystem::path path;
    bool catalog = false, forceIdentity = false, invalidated = false, selective = false;
    std::optional<std::string> info;
    std::vector<std::filesystem::path> identity, duration;
    std::unique_ptr<FileSnapshot> snapshot;
    bool prepared = false;
    std::optional<int> legacy;
    std::optional<std::string> identityStamp, durationStamp;
    CatalogCacheSession(const std::filesystem::path& root, bool light = false, bool verifyIdentity = false)
        : path(root), catalog(light), forceIdentity(verifyIdentity) {}
    FileSnapshot& Snapshot() {
        if (!snapshot) snapshot = std::make_unique<FileSnapshot>(path);
        return *snapshot;
    }
    bool CanReuse(const SelectiveCacheRecord& record) const {
        return catalog && info && record.catalogInfoFingerprint == info && record.sha1 && IsCanonicalHash(*record.sha1);
    }
    void PrepareValidation() {
        if (prepared) return;
        auto& files = Snapshot();
        legacy = files.LegacyHash();
        if (selective) { identityStamp = files.Fingerprint(identity); durationStamp = files.Fingerprint(duration); }
        prepared = true;
    }
    bool Reconcile(SelectiveCacheRecord& record) {
        if (record.sha1 && !IsCanonicalHash(*record.sha1)) record.sha1.reset();
        if (CanReuse(record)) return true;
        PrepareValidation();
        if (!legacy) return false;
        ReconcileCache(record, *legacy, selective,
            identityStamp, durationStamp,
            snapshot->LegacyCovers(identity), snapshot->LegacyCovers(duration));
        record.catalogInfoFingerprint = info;
        return true;
    }
    void PrepareRead(SelectiveCacheRecord& copy) {
        // Force verification on the returned copy only. An unchanged selected
        // map must not rewrite the entire persistent catalogue on every click.
        if (forceIdentity && !invalidated) { copy.sha1.reset(); invalidated = true; }
    }
};
}
