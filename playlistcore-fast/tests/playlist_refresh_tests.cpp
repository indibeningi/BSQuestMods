#include "IncrementalRefresh.hpp"
#include <iostream>
#include <stdexcept>
using namespace PlaylistCore::Incremental;
void check(bool condition, const char* text) { if (!condition) throw std::runtime_error(text); }
struct Song { std::string LevelID; std::optional<std::string> Hash; std::string extra; };
struct Level { std::string id; };
int main() {
    try {
        RefreshIndex index;
        std::vector<std::string> order{"b", "a"};
        check(EnsureOrder(order, "a") == 1 && EnsureOrder(order, "c") == 2 && order == std::vector<std::string>{"b", "a", "c"}, "new playlists lost configured order");
        check(EnsureOrder(order, "c") == 2 && order.size() == 3, "repeated notification duplicated playlist order");
        Stamp first{100, {}};
        check(index.Plan("a.bplist", first, 1) == Action::Parse, "first load must parse");
        index.Commit("a.bplist", first, 1);
        check(index.Plan("a.bplist", first, 1) == Action::Reuse, "duplicate notification reparsed playlist");
        check(index.Plan("a.bplist", first, 2) == Action::Rebind, "new catalog did not update membership");
        auto edited = first; edited.time += std::chrono::seconds(1);
        check(index.Plan("a.bplist", edited, 1) == Action::Parse, "file edit missed");
        check(index.Plan("a.bplist", edited, 1) == Action::Parse, "failed parse would be incorrectly committed");
        check(index.Plan("a.bplist", first, 1, true) == Action::Parse, "manual full reload ignored");
        check(index.Plan("a.bplist", std::nullopt, 1) == Action::Parse, "missing file cached");
        index.Forget("a.bplist");
        check(index.Plan("a.bplist", first, 1) == Action::Parse, "recreated file reused removed playlist");
        index.Clear();
        check(index.Plan("a.bplist", first, 1) == Action::Parse, "restart reused Unity-era state");
        Level a{"custom_level_A"}, b{"custom_level_B"};
        LookupMemo<Level*> memo;
        int lookups = 0;
        auto cachedLookup = [&](const std::string&) -> Level* { ++lookups; return nullptr; };
        memo.Begin(1);
        for (int i = 0; i < 100; ++i) memo.Get("not downloaded", cachedLookup);
        check(lookups == 1, "missing level queries not shared across playlists");
        memo.Begin(2); memo.Get("not downloaded", cachedLookup);
        check(lookups == 2, "new catalog reused a missing-level result");
        memo.Begin(2, true); memo.Get("not downloaded", cachedLookup);
        check(lookups == 3, "restart retained level pointers");
        bool downloaded = false;
        std::vector<Song> songs{{a.id, "A", "keep extra"}, {a.id, "A", "duplicate"}, {"broken_id", "A", "alias"}, {b.id, "B", "missing now"}};
        auto lookup = [&](const std::string& id) -> Level* {
            if (id == a.id || id == "A") return &a;
            if (downloaded && (id == b.id || id == "B")) return &b;
            return nullptr;
        };
        auto id = [](Level* level) { return level->id; };
        auto hash = [](const std::string& levelId) { return levelId.substr(13); };
        auto resolved = Resolve(songs, lookup, id, hash);
        check(resolved.changed && resolved.levels.size() == 1 && resolved.missing == 1 && songs.size() == 2, "deduplication or missing-song retention failed");
        check(songs[0].extra == "keep extra" && songs[1].extra == "missing now", "extra fields were lost");
        downloaded = true;
        resolved = Resolve(songs, lookup, id, hash);
        check(!resolved.changed && resolved.levels.size() == 2, "downloaded map not rebound without rewriting JSON");
        std::vector<Song> fallback{{"unknown_id", "B", "keep me"}};
        auto corrected = Resolve(fallback, lookup, id, hash);
        check(corrected.changed && fallback[0].LevelID == b.id && fallback[0].Hash == "B" && fallback[0].extra == "keep me", "hash fallback did not preserve canonical ID and extra data");
        auto again = Resolve(fallback, lookup, id, hash);
        check(!again.changed, "unchanged playlist would be saved again");
        std::cout << "Incremental playlists and membership tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
