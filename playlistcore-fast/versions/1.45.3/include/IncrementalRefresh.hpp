#pragma once
#include <filesystem>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <string>
#include <cstdint>
#include <type_traits>
#include <algorithm>

namespace PlaylistCore::Incremental {
inline size_t EnsureOrder(std::vector<std::string>& order, const std::string& path) {
    auto found = std::find(order.begin(), order.end(), path);
    if (found != order.end()) return static_cast<size_t>(found - order.begin());
    order.push_back(path);
    return order.size() - 1;
}
struct Stamp {
    uintmax_t size;
    std::filesystem::file_time_type time;
    bool operator==(const Stamp&) const = default;
};
inline std::optional<Stamp> FileStamp(const std::filesystem::path& path) {
    std::error_code ec;
    auto size = std::filesystem::file_size(path, ec);
    if (ec) return std::nullopt;
    auto time = std::filesystem::last_write_time(path, ec);
    if (ec) return std::nullopt;
    return Stamp{size, time};
}
enum class Action { Parse, Rebind, Reuse };
template<class Level> class LookupMemo {
    std::optional<uint64_t> generation;
    std::unordered_map<std::string, Level> levels;
public:
    void Begin(uint64_t current, bool reset = false) {
        if (reset || generation != current) { levels.clear(); generation = current; }
    }
    template<class Lookup> Level Get(const std::string& id, Lookup lookup) {
        auto found = levels.find(id);
        if (found != levels.end()) return found->second;
        return levels.emplace(id, lookup(id)).first->second;
    }
};
class RefreshIndex {
    struct Entry { Stamp stamp; uint64_t generation; };
    std::unordered_map<std::string, Entry> entries;
public:
    Action Plan(const std::string& path, const std::optional<Stamp>& stamp, uint64_t generation, bool force = false) const {
        auto found = entries.find(path);
        if (force || !stamp || found == entries.end() || found->second.stamp != *stamp) return Action::Parse;
        return found->second.generation != generation ? Action::Rebind : Action::Reuse;
    }
    void Commit(const std::string& path, const std::optional<Stamp>& stamp, uint64_t generation) {
        if (stamp) entries.insert_or_assign(path, Entry{*stamp, generation});
        else entries.erase(path);
    }
    void Forget(const std::string& path) { entries.erase(path); }
    void Clear() { entries.clear(); }
};
template<class Level> struct Membership {
    std::vector<Level> levels;
    bool changed = false;
    size_t missing = 0;
};
// Preserve missing entries for later downloads and all extra playlist fields.
// Normalize only a successful hash fallback; never silently drop unknown songs.
template<class Songs, class Lookup, class LevelId, class HashLookup>
auto Resolve(Songs& songs, Lookup lookup, LevelId levelId, HashLookup hash) {
    using Level = std::invoke_result_t<Lookup, const std::string&>;
    Membership<Level> result;
    result.levels.reserve(songs.size());
    std::unordered_set<std::string> inputIds, resolvedIds;
    for (auto it = songs.begin(); it != songs.end();) {
        if (!inputIds.insert(it->levelid).second) { it = songs.erase(it); result.changed = true; continue; }
        auto level = lookup(it->levelid);
        if (!level && it->hash) {
            level = lookup(*it->hash);
            if (level) {
                it->levelid = levelId(level);
                auto canonicalHash = hash(it->levelid);
                it->hash = canonicalHash.empty() ? std::nullopt : std::optional<std::string>(canonicalHash);
                result.changed = true;
            }
        }
        if (level) {
            if (!resolvedIds.insert(levelId(level)).second) { it = songs.erase(it); result.changed = true; continue; }
            result.levels.push_back(level);
        } else ++result.missing;
        ++it;
    }
    return result;
}
}
