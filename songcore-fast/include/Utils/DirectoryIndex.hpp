#pragma once
#include <algorithm>
#include <atomic>
#include <system_error>
#include <thread>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <fstream>
#include <cstdint>
#include <limits>

namespace SongCore::Utils {
// Writes files that are only a cache without making anybody wait: a busy disk needed
// almost four seconds for the directory index. Only the newest contents are kept.
class CacheWriter {
    using Write = std::function<bool(const std::filesystem::path&, const std::string&)>;
    struct State {
        std::mutex mutex;
        std::map<std::filesystem::path, std::string> waiting;
        bool running = false;
    };
    std::shared_ptr<State> state = std::make_shared<State>();
    Write write;
public:
    explicit CacheWriter(Write write) : write(std::move(write)) {}
    void Queue(const std::filesystem::path& file, std::string bytes) {
        std::lock_guard lock(state->mutex);
        state->waiting[file] = std::move(bytes);
        if (state->running) return;
        try {
            std::thread([state = state, write = write] {
                for (;;) {
                    decltype(State::waiting)::node_type next;
                    {
                        std::lock_guard lock(state->mutex);
                        if (state->waiting.empty()) { state->running = false; return; }
                        next = state->waiting.extract(state->waiting.begin());
                    }
                    try { write(next.key(), next.mapped()); } catch (...) {}  // Written again after the next change.
                }
            }).detach();
            state->running = true;
        } catch (const std::system_error&) {}  // The next change tries again.
    }
};

// Native-only: no Unity objects, reusable in host regression tests.
class DirectoryIndex {

    struct Entry {
        std::filesystem::file_time_type stamp;
        std::vector<std::filesystem::path> children;
        bool song = false;
    };
    std::unordered_map<std::filesystem::path, Entry> entries;
    bool dirty = false;
    static bool Within(const std::filesystem::path& root, const std::filesystem::path& path) {
        if (path != path.lexically_normal()) return false;
        const auto relative = path.lexically_relative(root);
        if (relative.empty()) return false;
        for (const auto& part : relative) if (part == "..") return false;
        return true;
    }
    template<class T> static bool Read(std::istream& in, T& value) {
        return bool(in.read(reinterpret_cast<char*>(&value), sizeof(value)));
    }
    template<class T> static void Write(std::ostream& out, T value) {
        out.write(reinterpret_cast<const char*>(&value), sizeof(value));
    }
    static bool ReadString(std::istream& in, std::string& value) {
        uint32_t size;
        if (!Read(in, size) || size > 4096) return false;
        value.resize(size);
        return bool(in.read(value.data(), size)) && value.find('\0') == std::string::npos;
    }
    static void WriteString(std::ostream& out, const std::string& value) {
        Write(out, static_cast<uint32_t>(value.size()));
        out.write(value.data(), value.size());
    }
public:
    size_t hits = 0, misses = 0, skipped = 0; // skipped are also hits
    // Cache files are optional hints. Every directory stamp is rechecked by Scan.
    // On any corruption or mismatch, keep the current index and enumerate normally.
    bool Load(const std::filesystem::path& file, const std::filesystem::path& root) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto size = fs::file_size(file, ec);
        if (ec || size > 64 * 1024 * 1024) return false;
        std::ifstream in(file, std::ios::binary);
        uint64_t magic; int64_t periodNum, periodDen; std::string savedRoot;
        uint32_t count;
        if (!Read(in, magic) || magic != 0x325844494353ULL ||
            !Read(in, periodNum) || periodNum != fs::file_time_type::period::num ||
            !Read(in, periodDen) || periodDen != fs::file_time_type::period::den ||
            !ReadString(in, savedRoot) || fs::path(savedRoot) != root ||
            !Read(in, count) || count > 200000) return false;
        decltype(entries) loaded;
        size_t totalChildren = 0;
        for (uint32_t i = 0; i < count; ++i) {
            std::string path; int64_t ticks; uint8_t song; uint32_t children;
            if (!ReadString(in, path) || !Within(root, fs::path(path)) ||
                !Read(in, ticks) || !Read(in, song) || song > 1 ||
                !Read(in, children) || children > 200000 || (totalChildren += children) > 200000) return false;
            Entry entry{fs::file_time_type(fs::file_time_type::duration(ticks)), {}, song != 0};
            for (uint32_t c = 0; c < children; ++c) {
                std::string child;
                if (!ReadString(in, child) || !Within(root, fs::path(child)) || fs::path(child).parent_path() != fs::path(path)) return false;
                entry.children.emplace_back(child);
            }
            if (!loaded.emplace(fs::path(path), std::move(entry)).second) return false;
        }
        if (in.peek() != std::char_traits<char>::eof()) return false;
        entries = std::move(loaded);
        dirty = false;
        return true;
    }
    bool Save(const std::filesystem::path& file, const std::filesystem::path& root) {
        const auto bytes = TakeChanges(root);
        if (!bytes) return true;
        if (WriteFile(file, *bytes)) return true;
        dirty = true;
        return false;
    }
    // What Save would write, or nothing if it is already saved.
    std::optional<std::string> TakeChanges(const std::filesystem::path& root) {
        if (!dirty) return std::nullopt;
        std::ostringstream out(std::ios::binary);
        Write(out, uint64_t{0x325844494353ULL});
        Write(out, int64_t{std::filesystem::file_time_type::period::num});
        Write(out, int64_t{std::filesystem::file_time_type::period::den});
        WriteString(out, root.string());
        Write(out, static_cast<uint32_t>(entries.size()));
        for (const auto& [path, entry] : entries) {
            auto ticks = entry.stamp.time_since_epoch().count();
            if (ticks < std::numeric_limits<int64_t>::min() || ticks > std::numeric_limits<int64_t>::max()) return std::nullopt;
            WriteString(out, path.string()); Write(out, static_cast<int64_t>(ticks));
            Write(out, static_cast<uint8_t>(entry.song));
            Write(out, static_cast<uint32_t>(entry.children.size()));
            for (const auto& child : entry.children) WriteString(out, child.string());
        }
        dirty = false;
        return std::move(out).str();
    }
    static bool WriteFile(const std::filesystem::path& file, const std::string& bytes) {
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        if (ec) return false;
        auto temporary = file; temporary += ".tmp";
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (out.fail()) return false;
        std::filesystem::rename(temporary, file, ec); // Atomic replacement on Quest/POSIX.
        return !ec;
    }
    // Folders of one depth are inspected in parallel: on the headset storage each
    // stat costs far more than the work around it. The index is only read while
    // workers run; it is updated afterwards on the calling thread.
    // `known` tells which songs the game already has. Their folders are not looked
    // at again unless `force`: with thousands of maps and a busy disk that took ten
    // seconds for every downloaded song. It is only called on the calling thread.
    std::vector<std::filesystem::path> Scan(const std::filesystem::path& root, bool force,
        const std::function<void(const std::filesystem::path&, const std::error_code&)>& onError,
        const std::function<bool(const std::filesystem::path&)>& known = {}) {
        namespace fs = std::filesystem;
        std::vector<fs::path> level{root}, songs;
        std::unordered_set<fs::path> visited;
        hits = misses = skipped = 0;
        while (!level.empty()) {
            std::erase_if(level, [&](const auto& path) { return !visited.insert(path).second; });
            std::vector<Probe> probes(level.size());
            std::vector<size_t> inspect;
            inspect.reserve(level.size());
            for (size_t i = 0; i < level.size(); ++i) {
                const auto found = force || !known ? entries.end() : entries.find(level[i]);
                if (found != entries.end() && found->second.song && found->second.children.empty() && known(level[i])) ++skipped;
                else inspect.push_back(i);
            }
            ForEach(inspect.size(), [&](size_t i) { probes[inspect[i]] = Inspect(level[inspect[i]], force); });
            std::vector<fs::path> next;
            for (size_t i = 0; i < level.size(); ++i) {
                const auto& path = level[i];
                auto& probe = probes[i];
                if (probe.enumerated) { dirty = true; ++misses; }
                if (probe.error) { entries.erase(path); onError(path, probe.error); continue; }
                const Entry* entry;
                if (probe.enumerated) entry = &entries.insert_or_assign(path, std::move(probe.fresh)).first->second;
                else { entry = &entries.find(path)->second; ++hits; }
                if (path != root && entry->song && !path.string().ends_with("autosaves")) songs.push_back(path);
                next.insert(next.end(), entry->children.begin(), entry->children.end());
            }
            level = std::move(next);
        }
        // Each index belongs to one root. Drop deleted/moved subtrees.
        if (std::erase_if(entries, [&](const auto& item) { return !visited.contains(item.first); })) dirty = true;
        return songs;
    }
private:
    struct Probe { Entry fresh; std::error_code error; bool enumerated = false; };
    // A map folder that changes while it is read is probably being extracted: look
    // again, and leave it for the next refresh if it does not settle.
    Probe Inspect(const std::filesystem::path& path, bool force) const {
        Probe probe;
        for (int attempt = 0; attempt < 3; ++attempt) {
            probe = InspectOnce(path, force);
            if (probe.error != std::errc::resource_unavailable_try_again) break;
        }
        return probe;
    }
    Probe InspectOnce(const std::filesystem::path& path, bool force) const {
        namespace fs = std::filesystem;
        Probe probe;
        auto& ec = probe.error;
        const auto stamp = fs::last_write_time(path, ec);
        if (ec) return probe;
        const auto found = entries.find(path);
        if (!force && found != entries.end() && found->second.stamp == stamp) return probe;
        probe.enumerated = true;
        probe.fresh.stamp = stamp;
        fs::directory_iterator it(path, ec), end;
        while (!ec && it != end) {
            // The type comes with the listing; symlink_status() would ask the
            // storage about every entry, one by one.
            const bool link = it->is_symlink(ec);
            const bool directory = !ec && !link && it->is_directory(ec);
            if (ec) break;
            if (directory) {
                // Mapper editor backups are not a second song library.
                // The original iterator skipped this folder but still
                // descended into its timestamped children.
                if (it->path().filename() != "autosaves") probe.fresh.children.push_back(it->path());
            }
            else if (it->path().filename() == "info.dat" || it->path().filename() == "Info.dat") probe.fresh.song = true;
            it.increment(ec);
        }
        if (ec) return probe;
        const auto after = fs::last_write_time(path, ec);
        if (ec || after == stamp) return probe;
        // Another download reached this folder meanwhile. Folders holding other
        // folders stay usable: what was there before is in the listing. Dropping it
        // would lose the whole library. The stamp makes the next scan read it again.
        if (!probe.fresh.children.empty()) probe.fresh.stamp = fs::file_time_type{};
        else ec = std::make_error_code(std::errc::resource_unavailable_try_again);
        return probe;
    }
    template<class Work> static void ForEach(size_t count, const Work& work) {
        std::atomic<size_t> next{0};
        auto run = [&] { for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;) work(i); };
        std::vector<std::thread> helpers;
        if (count >= 64) {
            const size_t wanted = std::min(7u, std::max(1u, std::thread::hardware_concurrency()) - 1);
            helpers.reserve(wanted);
            try { while (helpers.size() < wanted) helpers.emplace_back(run); }
            catch (const std::system_error&) {}  // Fewer helpers only means slower.
        }
        run();
        for (auto& helper : helpers) helper.join();
    }
};
}
