#include "Utils/DirectoryIndex.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <future>
#include <memory>

namespace fs = std::filesystem;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void touchDirectory(const fs::path& path) {
    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(2));
}
int main() {
    auto root = fs::temp_directory_path() / ("songcore-index-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto cache = root; cache += ".index";
    struct Cleanup { fs::path file; ~Cleanup() { std::error_code ec; fs::remove(file, ec); file += ".tmp"; fs::remove(file, ec); } } cleanup{cache};
    try {
        fs::create_directories(root / "pack" / "map");
        { std::ofstream file(root / "pack" / "map" / "Info.dat"); file << "{}"; }
        SongCore::Utils::DirectoryIndex index;
        size_t errors = 0;
        auto onError = [&](const auto& path, const auto& error) { ++errors; std::cerr << path << ": " << error.message() << '\n'; };
        auto first = index.Scan(root, false, onError);
        check(first.size() == 1 && index.misses == 3, "initial nested discovery");
        check(index.Scan(root, false, onError) == first && index.hits == 3 && index.misses == 0, "unchanged directories must reuse listings");
        check(index.Save(cache, root), "cannot persist directory index");
        SongCore::Utils::DirectoryIndex restored;
        check(restored.Load(cache, root), "cannot restore directory index");
        check(restored.Scan(root, false, onError) == first && restored.hits == 3 && restored.misses == 0, "restart must validate and reuse saved listings");
        check(!restored.Load(cache, root / "different"), "cache for a different root was accepted");
        {
            std::ifstream in(cache, std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(in)), {});
            const auto needle = (root / "pack").string();
            const auto at = bytes.find(needle);
            check(at != std::string::npos, "cache fixture missing child path");
            bytes.replace(at + needle.size() - 4, 4, "../.");
            std::ofstream out(cache, std::ios::binary | std::ios::trunc);
            out.write(bytes.data(), bytes.size()); out.close();
            check(!restored.Load(cache, root), "cache paths escaping the configured root were accepted");
        }
        { std::ofstream out(cache, std::ios::binary | std::ios::trunc); out << "truncated"; }
        check(!restored.Load(cache, root), "corrupt index was accepted");
        check(restored.Scan(root, false, onError) == first, "corruption replaced the live index");
        SongCore::Utils::DirectoryIndex cold;
        check(!cold.Load(cache, root) && cold.Scan(root, false, onError) == first && cold.misses == 3, "corrupt cache must fall back to normal discovery");
        index = std::move(restored);
        // A nested addition must be detected although the root timestamp is unchanged.
        auto rootStamp = fs::last_write_time(root);
        fs::create_directories(root / "pack" / "download");
        touchDirectory(root / "pack");
        check(index.Scan(root, false, onError).size() == 1, "incomplete downloads must not load");
        { std::ofstream file(root / "pack" / "download" / "info.dat"); file << "{}"; }
        touchDirectory(root / "pack" / "download");
        check(fs::last_write_time(root) == rootStamp, "fixture root timestamp changed");
        check(index.Scan(root, false, onError).size() == 2, "finished nested download not discovered");
        fs::remove(root / "pack" / "map" / "Info.dat"); touchDirectory(root / "pack" / "map");
        check(index.Scan(root, false, onError).size() == 1, "removed Info must invalidate listing");
        // Large levels are inspected by several threads with the same result.
        {
            const auto wide = root / "wide";
            for (int i = 0; i < 300; ++i) {
                const auto map = wide / std::to_string(i);
                fs::create_directories(map);
                std::ofstream(map / "Info.dat") << "{}";
            }
            SongCore::Utils::DirectoryIndex large;
            auto found = large.Scan(wide, false, onError);
            check(found.size() == 300 && large.misses == 301, "parallel discovery");
            check(large.Scan(wide, false, onError) == found && large.hits == 301 && large.misses == 0, "parallel reuse");
            fs::remove_all(wide / "7");
            touchDirectory(wide);
            check(large.Scan(wide, false, onError).size() == 299, "parallel removal");
            fs::remove_all(wide);
            touchDirectory(root);
        }
        // A song downloaded into a big library: songs the game has are not looked at
        // again, everything else is, and the new one appears.
        {
            const auto library = root / "library";
            for (int i = 0; i < 100; ++i) {
                fs::create_directories(library / std::to_string(i));
                std::ofstream(library / std::to_string(i) / "Info.dat") << "{}";
            }
            fs::create_directories(library / "pack" / "inner");
            std::ofstream(library / "pack" / "inner" / "Info.dat") << "{}";
            fs::create_directories(library / "unfinished");
            SongCore::Utils::DirectoryIndex live;
            size_t asked = 0;
            std::unordered_set<fs::path> loaded;
            auto known = [&](const fs::path& path) { ++asked; return loaded.contains(path); };
            for (auto& song : live.Scan(library, false, onError, known)) loaded.insert(song);
            check(loaded.size() == 101 && asked == 0 && live.skipped == 0, "first discovery must look at every folder");
            fs::create_directories(library / "new");
            std::ofstream(library / "new" / "Info.dat") << "{}";
            std::ofstream(library / "unfinished" / "Info.dat") << "{}";
            touchDirectory(library / "unfinished");
            touchDirectory(library);
            auto songs = live.Scan(library, false, onError, known);
            check(songs.size() == 103 && live.skipped == 101, "a new song was missed, or loaded ones were read again");
            check(live.misses == 3, "only the root and the changed folders have to be listed");
            // Deleted from the game and from the disk: its folder has to be checked again.
            loaded.erase(library / "7");
            fs::remove_all(library / "7");
            touchDirectory(library);
            check(live.Scan(library, false, onError, known).size() == 102, "deleted song still listed");
            // Replaced by a folder that is still being extracted.
            loaded.erase(library / "8");
            fs::remove(library / "8" / "Info.dat");
            touchDirectory(library / "8");
            check(live.Scan(library, false, onError, known).size() == 101, "a song that is not loaded must be verified");
            check(live.Scan(library, true, onError, known).size() == 101 && live.skipped == 0, "full refresh must look at every folder");
            fs::remove_all(library);
            touchDirectory(root);
        }
        // Another download reaching the library during discovery used to drop every
        // song, so the one just downloaded was reported missing.
        {
            const auto busy = root / "busy";
            for (int i = 0; i < 400; ++i) {
                fs::create_directories(busy / ("song" + std::to_string(i)));
                std::ofstream(busy / ("song" + std::to_string(i)) / "Info.dat") << "{}";
            }
            std::atomic<bool> stop{false};
            std::atomic<int> created{0};
            std::thread writer([&] {
                while (!stop) {
                    const auto n = std::to_string(created++ % 50);
                    std::error_code ec;
                    fs::create_directories(busy / ("other" + n), ec);
                    fs::last_write_time(busy, fs::file_time_type::clock::now() + std::chrono::seconds(created.load()), ec);
                    fs::remove(busy / ("other" + n), ec);
                }
            });
            SongCore::Utils::DirectoryIndex live;
            size_t fewest = 400;
            const auto quiet = [](const auto&, const auto&) {};
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < until) fewest = std::min(fewest, live.Scan(busy, false, quiet).size());
            stop = true; writer.join();
            check(created > 10 && fewest == 400, "songs were lost while another download was running");
            check(live.Scan(busy, false, quiet).size() == 400, "library not read again once it settled");
            const auto saved = cache; check(live.Save(saved, busy), "cannot save an index read during changes");
            fs::remove_all(busy);
            touchDirectory(root);
        }
        // A slow disk must not hold a refresh back, and the newest index has to win.
        {
            std::promise<void> release;
            auto open = release.get_future().share();
            auto writes = std::make_shared<std::atomic<int>>(0);
            auto finished = std::make_shared<std::promise<void>>();
            const auto queued = std::chrono::steady_clock::now();
            {
                SongCore::Utils::CacheWriter writer([open, writes, finished](const auto& file, const auto& bytes) {
                    open.wait();
                    const bool written = SongCore::Utils::DirectoryIndex::WriteFile(file, bytes);
                    ++*writes;
                    if (bytes == "index 19") finished->set_value();
                    return written;
                });
                for (int i = 0; i < 20; ++i) writer.Queue(cache, "index " + std::to_string(i));
                check(std::chrono::steady_clock::now() - queued < std::chrono::seconds(1), "queueing waited for the disk");
            }
            release.set_value();
            // Windows cannot replace a file while it is open: read it only once it is written.
            check(finished->get_future().wait_for(std::chrono::seconds(30)) == std::future_status::ready, "the newest index was never written");
            std::ifstream in(cache, std::ios::binary);
            const std::string contents((std::istreambuf_iterator<char>(in)), {});
            check(contents == "index 19" && *writes <= 2, "the newest index was not the one saved");
        }
        // Explicit full refresh bypasses timestamps even if an external tool preserves them.
        auto stamp = fs::last_write_time(root / "pack" / "map");
        { std::ofstream file(root / "pack" / "map" / "Info.dat"); file << "{}"; }
        fs::last_write_time(root / "pack" / "map", stamp);
        check(index.Scan(root, true, onError).size() == 2 && index.hits == 0, "full refresh must bypass cache");
        fs::remove_all(root / "pack" / "download"); touchDirectory(root / "pack");
        check(index.Scan(root, false, onError).size() == 1, "deleted subtree retained");
        fs::create_directories(root / "pack" / "autosaves" / "backup");
        { std::ofstream file(root / "pack" / "autosaves" / "backup" / "Info.dat"); file << "{}"; }
        touchDirectory(root / "pack");
        check(index.Scan(root, true, onError).size() == 1, "editor autosaves must not be loaded as songs");
        auto previousErrors = errors;
        check(index.Scan(root / "absent", false, onError).empty() && errors == previousErrors + 1, "missing root must be reported");
        fs::remove_all(root);
        std::cout << "Directory index regression tests passed\n";
        return 0;
    } catch (const std::exception& e) { fs::remove_all(root); std::cerr << e.what() << '\n'; return 1; }
}
