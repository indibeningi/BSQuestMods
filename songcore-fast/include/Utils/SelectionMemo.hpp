#pragma once
#include "Utils/FileSnapshot.hpp"
#include <mutex>
#include <unordered_map>
#include <vector>

namespace SongCore::Utils {
// Maps whose canonical SHA1 was verified during this session. A hit requires the
// same size and nanosecond modification time of every file that was hashed or
// measured, so reselecting a song does not reread all of them.
class SelectionMemo {
public:
    struct Stamp { std::string identity, duration; };
    static std::optional<Stamp> Capture(const std::filesystem::path& map,
        const std::vector<std::filesystem::path>& identity, const std::vector<std::filesystem::path>& duration) {
        if (identity.empty()) return std::nullopt;
        FileSnapshot files(map);
        auto first = files.Fingerprint(identity), second = files.Fingerprint(duration);
        if (!first || !second) return std::nullopt;
        return Stamp{*first, *second};
    }
    // The stamp must be captured before the files are hashed: a change made
    // while hashing then looks like a change on the next selection.
    void Remember(const std::filesystem::path& map, std::vector<std::filesystem::path> identity,
        std::vector<std::filesystem::path> duration, Stamp stamp, std::string sha1, float seconds) {
        std::lock_guard lock(mutex);
        entries.insert_or_assign(map.string(),
            Entry{std::move(identity), std::move(duration), std::move(stamp), std::move(sha1), seconds});
    }
    // Returns the verified hash and duration while the files are unchanged.
    std::optional<std::pair<std::string, float>> Find(const std::filesystem::path& map) {
        Entry entry;
        {
            std::lock_guard lock(mutex);
            auto found = entries.find(map.string());
            if (found == entries.end()) return std::nullopt;
            entry = found->second;
        }
        auto now = Capture(map, entry.identity, entry.duration);
        if (now && now->identity == entry.stamp.identity && now->duration == entry.stamp.duration)
            return std::pair{entry.sha1, entry.seconds};
        std::lock_guard lock(mutex);
        entries.erase(map.string());
        return std::nullopt;
    }
private:
    struct Entry {
        std::vector<std::filesystem::path> identity, duration;
        Stamp stamp;
        std::string sha1;
        float seconds = 0;
    };
    std::mutex mutex;
    std::unordered_map<std::string, Entry> entries;
};
}
