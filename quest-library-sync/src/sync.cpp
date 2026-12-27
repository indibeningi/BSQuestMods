#include "sync.hpp"
#include "storage.hpp"
#include "runtime_policy.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace qls {
namespace {
void require(bool ok, const std::string& text) { if (!ok) throw std::runtime_error(text); }
std::string unique() {
    static std::atomic_uint serial{0};
    return std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial);
}
void boundary(const Options& options, const std::string& point) { if (options.boundary) options.boundary(point); }
fs::path workRoot(const fs::path& root) { return root.parent_path() / (".quest-library-sync-" + root.filename().string()); }
bool beneath(const fs::path& file, const fs::path& root) {
    auto rel = file.lexically_normal().lexically_relative(root.lexically_normal());
    return !rel.empty() && rel != "." && *rel.begin() != ".." && !rel.is_absolute();
}
void noLinks(const fs::path& path) {
    require(path.is_absolute() && path == path.lexically_normal(), "Non-canonical transaction path");
    for (auto at = path; !at.empty() && at != at.parent_path(); at = at.parent_path())
        require(!fs::is_symlink(fs::symlink_status(at)), "Symlink in transaction path");
}
bool inRoots(const fs::path& path, const std::vector<fs::path>& roots) {
    return std::any_of(roots.begin(), roots.end(), [&](const auto& root) { return beneath(path, root); });
}
// "<digits>-<digits>", as written by unique().
bool ownId(const std::string& text) {
    const auto dash = text.find('-');
    return dash != std::string::npos && dash > 0 && dash + 1 < text.size() &&
        text.substr(0, dash).find_first_not_of("0123456789") == std::string::npos &&
        text.substr(dash + 1).find_first_not_of("0123456789") == std::string::npos;
}
// The time in such a name.
std::chrono::system_clock::duration ownAge(const std::string& id) {
    long long made = 0;
    try { made = std::stoll(id); } catch (const std::exception&) {}
    return std::chrono::system_clock::now().time_since_epoch() - std::chrono::system_clock::duration(made);
}
// A temporary of storage::writeJson, left by a game that is no longer running.
bool abandonedWrite(const std::string& name) {
#ifdef _WIN32
    const auto process = _getpid();
#else
    const auto process = ::getpid();
#endif
    return name.starts_with(".qmc-write-") && name.ends_with(".tmp") &&
        !name.starts_with(".qmc-write-" + std::to_string(process) + "-");
}
// The file that makes a folder a map, for SongCore and for this mod.
fs::path infoFile(const fs::path& directory) {
    for (const auto* name : {"Info.dat", "info.dat"}) if (fs::is_regular_file(directory / name)) return directory / name;
    return {};
}
// Android renames a folder on shared storage by rewriting its media index (over
// 10 s on a large library); renaming a file is immediate. So a staged map moves
// in file by file, Info.dat last: until then the folder is not a map.
void publishMap(const Options& options, const fs::path& stage, const fs::path& dest) {
    noLinks(stage); noLinks(dest);
    require(infoFile(dest).empty(), "Install destination was changed externally");
    fs::path info; // as listed: Quest storage ignores case, so asking by name would not tell
    std::vector<fs::path> files;
    for (const auto& item : fs::recursive_directory_iterator(stage)) {
        require(!item.is_symlink(), "Symlink in map directory");
        if (!item.is_regular_file()) continue;
        if (info.empty() && item.path().parent_path() == stage && lower(item.path().filename().string()) == "info.dat") info = item.path();
        else files.push_back(item.path());
    }
    require(!info.empty(), "Staged map has no Info.dat");
    files.push_back(info);
    fs::create_directories(dest); storage::syncDirectory(dest.parent_path());
    for (const auto& file : files) {
        const auto target = dest / file.lexically_relative(stage);
        noLinks(target);
        fs::create_directories(target.parent_path());
        if (file == info) storage::syncDirectory(dest);
        fs::rename(file, target);
        if (file != info) boundary(options, "moving");
    }
    storage::syncDirectory(dest);
    std::error_code ignored; fs::remove_all(stage, ignored); // only empty folders remain
}
std::vector<fs::path> playlistFiles(const Options& options) {
    std::set<fs::path> files;
    for (const auto& root : options.playlistRoots) {
        if (!fs::exists(root)) continue;
        noLinks(root);
        for (const auto& item : fs::recursive_directory_iterator(root)) {
            require(!item.is_symlink(), "Symlink in playlist library");
            auto ext = lower(item.path().extension().string());
            if (item.is_regular_file() && (ext == ".bplist" || ext == ".json")) files.insert(item.path());
        }
    }
    return {files.begin(), files.end()};
}
std::string songHash(const Json& song) {
    auto hash = song.value("hash", std::string());
    if (!validHash(hash)) {
        auto id = song.value("levelid", std::string());
        if (id.starts_with("custom_level_")) hash = id.substr(13, 40);
    }
    return validHash(hash) ? lower(hash) : "";
}
bool keyValid(const std::string& key) {
    return !key.empty() && key.size() <= 16 && std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isxdigit(c); });
}
Json transaction() { return {{"schema", 1}, {"id", unique()}, {"installs", Json::array()}, {"playlists", Json::array()}}; }
void validateTransaction(const Options& options, const Json& tx) {
    require(tx.at("schema") == 1, "Unknown transaction version");
    std::vector<fs::path> work;
    for (const auto& root : options.roots) work.push_back(workRoot(root));
    std::set<std::string> destinations;
    for (const auto& row : tx.at("installs")) {
        fs::path stage = row.at("stage").get<std::string>(), dest = row.at("path").get<std::string>();
        noLinks(stage); noLinks(dest);
        require(inRoots(stage, work) && inRoots(dest, options.roots), "Install escapes library");
        require(validHash(row.at("hash")) && validHash(row.at("fingerprint")), "Invalid install fingerprint");
        require(destinations.insert(dest.string()).second, "Duplicate install destination");
    }
    for (const auto& row : tx.at("playlists")) {
        fs::path path = row.at("path").get<std::string>(); noLinks(path);
        require(inRoots(path, options.playlistRoots), "Playlist edit escapes library");
        require(row.at("before").is_object() && row.at("after").is_object(), "Invalid playlist edit");
        require(destinations.insert(path.string()).second, "Duplicate playlist destination");
    }
}
// Cheap identity of a map directory, checked again before deleting it.
Json retireStamp(const fs::path& directory) {
    std::map<std::string, Json> files;
    for (const auto& item : fs::recursive_directory_iterator(directory)) {
        require(!item.is_symlink(), "Symlink in map directory");
        if (!item.is_regular_file() || generatedFile(item.path())) continue;
        files[item.path().lexically_relative(directory).generic_string()] =
            Json::array({item.file_size(), static_cast<int64_t>(item.last_write_time().time_since_epoch().count())});
    }
    return Json(files);
}
uint64_t stampBytes(const Json& stamp) {
    uint64_t total = 0;
    for (const auto& file : stamp) total += file.at(0).get<uint64_t>();
    return total;
}
Json retirements(const fs::path& state) {
    try {
        if (fs::exists(state / "retire.json")) return Json::parse(readText(state / "retire.json")).at("items");
    } catch (const std::exception&) { /* the next check finds those maps again */ }
    return Json::array();
}
struct Retired { fs::path path, replacement; };
void queueRetirements(const Options& options, const std::vector<Retired>& maps) {
    auto items = retirements(options.state);
    for (const auto& [path, replacement] : maps) {
        const auto root = std::find_if(options.roots.begin(), options.roots.end(), [&](const auto& r) { return beneath(path, r); });
        require(root != options.roots.end(), "Map outside library");
        for (auto it = items.begin(); it != items.end();) it = it->value("path", std::string()) == path.string() ? items.erase(it) : it + 1;
        items.push_back({{"path", path.string()}, {"root", root->string()},
            {"replacement", replacement.string()}, {"stamp", retireStamp(path)}});
    }
    storage::writeJson(options.state / "retire.json", {{"schema", 1}, {"items", std::move(items)}});
    boundary(options, "queued");
}
// One previous version of each playlist, replaced every time it changes.
void backupPlaylist(const Options& options, const fs::path& path, const Json& before) {
    const auto root = std::find_if(options.playlistRoots.begin(), options.playlistRoots.end(), [&](const auto& r) { return beneath(path, r); });
    try {
        const auto backup = options.state / "playlist-backups" / path.lexically_relative(*root);
        fs::create_directories(backup.parent_path());
        storage::writeJson(backup, before);
    } catch (const std::exception&) { /* no room: the change itself is still atomic */ }
}
// recovering: the plan is from an earlier start. Its installs have to be read
// again, and a playlist edited since then keeps that edit.
void applyTransaction(const Options& options, const Json& tx, bool recovering) {
    validateTransaction(options, tx);
    for (const auto& row : tx.at("installs")) {
        fs::path stage = row.at("stage").get<std::string>(), dest = row.at("path").get<std::string>();
        const bool pending = fs::is_directory(stage) && !infoFile(stage).empty();
        if (pending) publishMap(options, stage, dest);
        // A replayed move may be half from an earlier run: check the result.
        if (!pending || recovering) require(fs::is_directory(dest) && treeHash(dest) == row.at("fingerprint").get<std::string>() &&
            mapHash(dest) == row.at("hash").get<std::string>(), "Installed map missing or changed");
        if (!pending) { std::error_code ignored; fs::remove_all(stage, ignored); }
        boundary(options, "installed");
    }
    for (const auto& row : tx.at("playlists")) {
        const fs::path path = row.at("path").get<std::string>();
        if (recovering && !fs::exists(path)) continue;
        const auto current = parseJson(readText(path));
        if (current != row.at("after")) {
            if (recovering && current != row.at("before")) continue;
            require(current == row.at("before"), "Playlist changed externally; original retained: " + path.string());
            backupPlaylist(options, path, row.at("before"));
            storage::writeJson(path, row.at("after"));
        }
        boundary(options, "playlist");
    }
    require(fs::remove(options.state / "active.json"), "Cannot finish transaction journal");
    storage::syncDirectory(options.state);
    boundary(options, "done");
}
// Gives up a transaction. An installed map stays if it is whole.
void discard(const Options& options, const Json& tx) {
    validateTransaction(options, tx);
    for (const auto& row : tx.at("installs")) {
        const fs::path stage = row.at("stage").get<std::string>(), dest = row.at("path").get<std::string>();
        bool whole = false;
        try { whole = mapHash(dest) == row.at("hash").get<std::string>(); } catch (const std::exception&) {}
        // The folder is ours unless it already holds another Info.dat.
        if (!whole && (infoFile(dest).empty() || infoFile(stage).empty())) {
            if (const auto info = infoFile(dest); !info.empty()) fs::remove(info);
            fs::remove_all(dest);
        }
        fs::remove_all(stage);
    }
}
// Keeps a note on disk while something that could crash the game is running.
struct Guarded {
    const CrashGuard& guard; std::string key;
    Guarded(const CrashGuard& g, std::string k) : guard(g), key(std::move(k)) { guard.enter(key); }
    ~Guarded() { guard.leave(key); }
    Guarded(const Guarded&) = delete;
};
// Only what this mod uses: the full answers of a large library take a lot of memory.
Json trimmed(const Json& map) {
    if (map.is_null()) return nullptr;
    auto versions = Json::array();
    for (const auto& version : map.at("versions")) {
        auto& row = versions.emplace_back(Json::object());
        for (const auto* field : {"hash", "state", "createdAt", "downloadURL"}) if (version.contains(field)) row[field] = version[field];
    }
    return {{"versions", std::move(versions)}};
}
Json versionOf(const Json& map, const std::string& hash) {
    for (const auto& version : map.at("versions")) if (lower(version.at("hash").get<std::string>()) == hash) return version;
    return nullptr;
}
constexpr uint64_t archiveLimit = 512ULL * 1024 * 1024;
class Worker {
    const Options& opt;
    std::atomic_bool& cancel;
    const Download& download;
    const std::function<void(std::string)>& progress;
    const CrashGuard guard;
    std::map<std::string, std::vector<Map>> maps;
    std::map<std::string, Json> metadata;
    std::vector<fs::path> lists;
    struct ListInfo { fs::file_time_type time; std::set<std::string> hashes; bool valid = false, synced = false; };
    std::map<fs::path, ListInfo> listIndex;
    std::set<std::string> replaced; // revisions counted in `replacedBytes`
    uint64_t replacedBytes = 0;     // on disk next to their replacement until the next start
    std::set<std::string> superseded; // hashes the current playlist brought a newer revision of
    bool updatesWait = false;       // no more of those fit before the next start
    std::map<std::string, bool> pinnedAhead;
    int unfit = 0; // maps in a row for which there was no room
    std::vector<std::string> nextLists;
    Json report{{"updated_playlists", 0}, {"installed_maps", 0}, {"updated_maps", 0}, {"removed_duplicates", 0},
                {"preserved_unavailable", 0}, {"local_playlists", 0}, {"checked_maps", 0}, {"postponed", 0},
                {"available_updates", 0}, {"exact_duplicates", 0}, {"errors", Json::array()}};
    Downloads ahead; // last: its threads use the members above
    void count(const char* field, int amount = 1) { report[field] = report[field].get<int>() + amount; }
    void checkpoint() {
        if (opt.pause) opt.pause();
        if (cancel) throw std::runtime_error("Cancelled");
    }
    uint64_t available() const {
        const auto free = freeSpace(opt, opt.state);
        return free > opt.reserveBytes ? free - opt.reserveBytes : 0;
    }
    void room(uint64_t bytes) const {
        if (available() < bytes) throw Postponed(true, "Not enough free space for this map.");
    }
    // Whether BeatSaver answers at all, however it answers.
    bool online() {
        Payload body(1024 * 1024);
        try { download("https://api.beatsaver.com/", body, 1024 * 1024, cancel); }
        catch (const HttpError&) {}
        catch (const std::exception&) { return false; }
        return true;
    }
    std::shared_ptr<Payload> fetch(const std::string& url, uint64_t limit, bool archive) {
        require(permittedUrl(url), "Only HTTPS sources with safe hostnames are supported");
        for (int attempt = 0; ; ++attempt) {
            checkpoint();
            // A ZIP has to fit expanded; one too large for memory, twice.
            auto body = std::make_shared<Payload>(archive ? opt.memoryBytes : limit, opt.state / ("download-" + unique()),
                [this, archive](uint64_t size) { if (archive) room(size > opt.memoryBytes ? size * 2 : size); });
            try { download(url, *body, limit, cancel); body->finish(); return body; }
            catch (const HttpError& error) {
                if (attempt >= 3 || !(error.status == 429 || error.status >= 500)) throw;
                for (int i = 0; i < (1 << attempt) * 20; ++i) { checkpoint(); std::this_thread::sleep_for(std::chrono::milliseconds(100)); }
            }
            catch (const Postponed&) { throw; }
            catch (const std::exception& e) {
                checkpoint();
                if (body->onDisk()) room(1);
                // Without this, an hour without Wi-Fi would use up the attempts of every item.
                if (!online()) { checkpoint(); throw OfflineError(std::string("No connection to BeatSaver. ") + e.what()); }
                throw;
            }
        }
    }
    Json fetchJson(const std::string& url) {
        constexpr uint64_t limit = 32ULL * 1024 * 1024;
        auto body = ahead.take(url, cancel);
        if (!body || body->size() > limit) body = fetch(url, limit, false);
        return parseJson(body->bytes());
    }
    Json lookup(const std::string& hash, const std::string& key = "") {
        const auto path = validHash(hash) ? "hash/" + lower(hash) : keyValid(key) ? "id/" + key : "";
        require(!path.empty(), "Song has no usable BeatSaver hash or key");
        if (!metadata.contains(path)) {
            try { metadata[path] = trimmed(fetchJson("https://api.beatsaver.com/maps/" + path)); }
            catch (const HttpError& e) { if (e.status != 404 && e.status != 410) throw; metadata[path] = nullptr; }
        }
        return metadata.at(path);
    }
    // One request per 50 songs instead of one each. Anything the batch does not
    // answer is looked up individually afterwards, with its own error handling.
    void prefetchMetadata(const std::vector<std::string>& hashes) {
        std::vector<std::string> todo; std::set<std::string> seen;
        for (const auto& value : hashes) {
            const auto hash = lower(value);
            if (validHash(hash) && seen.insert(hash).second && !metadata.contains("hash/" + hash)) todo.push_back(hash);
        }
        for (size_t first = 0; first < todo.size(); first += 50) {
            const auto last = std::min(todo.size(), first + 50);
            if (last - first < 2) break;
            auto url = "https://api.beatsaver.com/maps/hash/" + todo[first];
            for (size_t i = first + 1; i < last; ++i) url += "," + todo[i];
            checkpoint();
            try {
                const auto batch = fetchJson(url);
                if (!batch.is_object() || batch.contains("versions")) break;
                for (size_t i = first; i < last; ++i) if (batch.contains(todo[i])) metadata["hash/" + todo[i]] = trimmed(batch.at(todo[i]));
            } catch (const OfflineError&) { throw; }
            catch (const std::exception&) { checkpoint(); break; }
        }
    }
    static Failure kind(const std::exception& e) {
        if (dynamic_cast<const PermanentError*>(&e)) return Failure::permanent;
        if (dynamic_cast<const OfflineError*>(&e)) return Failure::offline;
        if (const auto* later = dynamic_cast<const Postponed*>(&e)) return later->space ? Failure::space : Failure::restart;
        const auto* http = dynamic_cast<const HttpError*>(&e);
        return http && (http->status == 404 || http->status == 410) ? Failure::permanent : Failure::retry;
    }
    bool present(const std::string& hash) const {
        const auto found = maps.find(hash);
        return found != maps.end() && !found->second.empty();
    }
    void error(const fs::path& path, const std::exception& e) {
        report["errors"].push_back({{"path", path.string()}, {"message", e.what()}});
        // An incomplete commit must be recovered before any subsequent transaction.
        if (fs::exists(opt.state / "active.json")) throw std::runtime_error(std::string("Recovery required: ") + e.what());
    }
    // Only from a catch block.
    void failed(bool playlist, const std::string& id, const fs::path& path, const std::exception& e) {
        const auto reason = kind(e);
        if (opt.itemFailed) opt.itemFailed(playlist, id, e.what(), reason);
        if (reason == Failure::offline) throw;
        if (reason == Failure::space || reason == Failure::restart) count("postponed");
        else error(path, e);
    }
    static Json stamp(const fs::path& directory, const std::string& name) {
        const auto file = directory / name;
        return Json::array({name, fs::file_size(file), static_cast<int64_t>(fs::last_write_time(file).time_since_epoch().count())});
    }
    // Unchanged maps (same size and time of every hashed file) are not read again.
    std::string knownHash(const fs::path& directory, const Json& known, Json& next, bool careful) {
        const auto key = directory.string();
        if (const auto entry = known.find(key); entry != known.end()) try {
            bool same = validHash(entry->at("hash"));
            for (const auto& file : entry->at("files")) {
                if (!same) break;
                same = stamp(directory, file.at(0).get<std::string>()) == file;
            }
            if (same) { next[key] = *entry; return entry->at("hash").get<std::string>(); }
        } catch (const std::exception&) {}
        if (guard.blocked("read " + key)) throw PermanentError("Skipped: the game closed several times while reading this map.");
        std::optional<Guarded> reading;
        if (careful) reading.emplace(guard, "read " + key);
        std::vector<std::string> used;
        auto hash = mapHash(directory, &used);
        used.push_back(fs::exists(directory / "Info.dat") ? "Info.dat" : "info.dat");
        auto files = Json::array();
        for (const auto& name : used) files.push_back(stamp(directory, name));
        next[key] = {{"hash", hash}, {"files", std::move(files)}};
        return hash;
    }
    // An install that never got its Info.dat. Only this mod uses these names.
    static bool unfinishedInstall(const fs::path& directory, const fs::path& root) {
        const auto name = directory.filename().string();
        return directory.parent_path() == root && name.starts_with("QLS-") && validHash(name.substr(4));
    }
    void scan() {
        lists = playlistFiles(opt);
        const auto cacheFile = opt.state / "map-hashes.json";
        Json known = Json::object(), next = Json::object();
        try { if (fs::exists(cacheFile)) known = Json::parse(readText(cacheFile, 64ULL * 1024 * 1024)).at("maps"); }
        catch (const std::exception&) { known = Json::object(); }
        const auto save = [&](bool complete) {
            try {
                auto rows = next;
                if (!complete) for (const auto& [path, row] : known.items()) if (!rows.contains(path)) rows[path] = row;
                if (rows != known) storage::writeJson(cacheFile, {{"maps", std::move(rows)}});
            } catch (const std::exception&) { /* only a cache */ }
        };
        // Noting every map would be slow, so that starts after two interrupted scans.
        const bool careful = guard.attempts("scan") >= 2;
        const Guarded scanning(guard, "scan");
        auto saved = std::chrono::steady_clock::now();
        std::set<fs::path> visited;
        try {
            for (const auto& root : opt.roots) {
                require(fs::is_directory(root), "SongCore library is missing"); noLinks(root);
                for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
                    checkpoint();
                    if (it->is_symlink()) { if (it->is_directory()) it.disable_recursion_pending(); continue; }
                    if (!it->is_directory()) continue;
                    auto dir = it->path();
                    if (infoFile(dir).empty()) {
                        if (!opt.verifyOnly && unfinishedInstall(dir, root)) {
                            it.disable_recursion_pending();
                            std::error_code ignored; fs::remove_all(dir, ignored);
                        }
                        continue;
                    }
                    it.disable_recursion_pending(); if (!visited.insert(dir).second) continue;
                    progress("Reading maps: " + std::to_string(visited.size()));
                    try { auto hash = knownHash(dir, known, next, careful); maps[hash].push_back({dir, hash}); }
                    catch (const std::exception& e) { error(dir, e); }
                    // The first scan of a large library takes minutes: keep what is done.
                    if (const auto now = std::chrono::steady_clock::now(); now - saved > std::chrono::seconds(30)) { save(false); saved = now; }
                }
            }
        } catch (const std::exception&) { save(false); throw; }
        save(true);
    }
    // Versions up to 0.4 moved replaced maps to an archive that nothing emptied. A
    // copy goes when the library has that map, or the one that replaced it.
    void cleanArchive() {
        bool kept = false;
        for (const auto& root : opt.roots) {
            const auto archive = workRoot(root) / "archive";
            if (!fs::is_directory(archive)) continue;
            noLinks(archive);
            for (const auto& entry : std::vector<fs::directory_entry>(fs::directory_iterator(archive), fs::directory_iterator())) {
                checkpoint();
                if (entry.is_symlink() || !entry.is_directory()) continue;
                bool superseded = false;
                try {
                    const auto tx = Json::parse(readText(opt.state / "history" / (entry.path().filename().string() + ".json"), archiveLimit));
                    superseded = !tx.at("installs").empty();
                    for (const auto& row : tx.at("installs")) superseded = superseded && completeMap(row.at("path").get<std::string>());
                } catch (const std::exception&) {}
                for (const auto& map : std::vector<fs::directory_entry>(fs::directory_iterator(entry), fs::directory_iterator())) try {
                    if (superseded || present(mapHash(map.path()))) fs::remove_all(map.path());
                } catch (const std::exception&) {}
                std::error_code ignored; fs::remove(entry.path(), ignored);
            }
            std::error_code ignored; fs::remove(archive, ignored);
            fs::remove(archive.parent_path(), ignored);
            kept = kept || fs::exists(archive);
        }
        std::error_code ignored;
        if (!kept) fs::remove_all(opt.state / "history", ignored);
    }
    // Extracts one version next to the library. Nothing is in the library yet.
    Json stageInstall(const Json& version) {
        checkpoint(); auto hash = lower(version.at("hash").get<std::string>());
        require(validHash(hash), "Invalid BeatSaver version hash");
        const auto url = version.at("downloadURL").get<std::string>();
        const auto root = opt.roots.front(), work = workRoot(root);
        // Refuse before anything is journaled: recovery could never finish it.
        if (!infoFile(root / ("QLS-" + hash)).empty()) throw PermanentError("A map already occupies the destination");
        if (guard.blocked("install " + hash)) throw PermanentError("Skipped: the game closed several times while installing this map.");
        // After ten in a row did not fit, stop asking for the size of the rest.
        room(unfit < 10 ? 64 * 1024 : UINT64_MAX);
        noLinks(work); fs::create_directories(work);
        const auto stage = work / ("stage-" + unique());
        try {
            auto zip = ahead.take(url, cancel);
            if (!zip) zip = fetch(url, archiveLimit, true);
            checkpoint();
            const Guarded installing(guard, "install " + hash);
            const auto fingerprint = extractMap(*zip, stage, hash, available(), cancel);
            unfit = 0;
            boundary(opt, "staged");
            return {{"stage", stage.string()}, {"path", (root / ("QLS-" + hash)).string()}, {"hash", hash}, {"fingerprint", fingerprint}};
        } catch (const std::exception& e) {
            std::error_code ignored; fs::remove_all(stage, ignored);
            if (dynamic_cast<const Postponed*>(&e)) ++unfit;
            // Something else filled the disk while this was being written.
            else if (kind(e) == Failure::retry && !cancel) room(1);
            throw;
        }
    }
    void commitStaged(const Json& tx) {
        try { checkpoint(); commit(opt, tx); }
        catch (const std::exception&) {
            // A journal owns its stage until recovered.
            std::error_code ignored;
            if (!fs::exists(opt.state / "active.json", ignored) && !ignored)
                for (const auto& row : tx.at("installs")) fs::remove_all(fs::path(row.at("stage").get<std::string>()), ignored);
            throw;
        }
    }
    static long long since(std::chrono::steady_clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    }
    // The game may be using a replaced revision, so it stays until the next start.
    // That limits how many can be replaced now: the space of both is taken.
    uint64_t admitReplacement(const std::vector<Map>& old) {
        uint64_t bytes = 0;
        for (const auto& map : old) if (!replaced.contains(map.path.string())) bytes += stampBytes(retireStamp(map.path));
        updatesWait = replacedBytes && replacedBytes + bytes > opt.retireBytes;
        if (updatesWait) throw Postponed(false, "Waiting for the next game start, when replaced revisions are deleted.");
        return bytes;
    }
    void noteReplacement(const std::vector<Map>& old, uint64_t bytes) {
        for (const auto& map : old) replaced.insert(map.path.string());
        replacedBytes += bytes;
    }
    // Stages and publishes one version as its own transaction.
    void install(const Json& version, const std::vector<Map>& old) {
        const auto hash = lower(version.at("hash").get<std::string>());
        const auto bytes = opt.replaces ? admitReplacement(old) : 0;
        auto start = std::chrono::steady_clock::now();
        auto tx = transaction(); tx["installs"].push_back(stageInstall(version));
        const auto stageMs = since(start);
        start = std::chrono::steady_clock::now(); commitStaged(tx);
        maps[hash].push_back({tx["installs"][0]["path"].get<std::string>(), hash});
        if (opt.replaces) noteReplacement(old, bytes);
        count("installed_maps");
        if (opt.installed) opt.installed(hash, stageMs, since(start));
    }
    // The version to replace this one with; null when there is none. A local draft
    // or newer revision is never downgraded. One that is already here, such as the
    // one a playlist asks for, is better than downloading yet another.
    Json newerVersion(const Json& map, const std::string& hash) const {
        const auto latest = publishedVersion(map);
        if (latest.is_null() || lower(latest.at("hash").get<std::string>()) == hash) return nullptr;
        const auto current = versionOf(map, hash);
        if (current.is_null()) throw PermanentError("Hash lookup returned a different map");
        const auto before = current.value("createdAt", std::string()), after = latest.value("createdAt", std::string());
        Json here; std::string newest = before;
        if (!before.empty()) for (const auto& version : map.at("versions"))
            if (const auto date = version.value("createdAt", std::string()); date > newest && present(lower(version.at("hash").get<std::string>()))) { here = version; newest = date; }
        if (!here.is_null()) return here;
        if (before.empty() || after.empty()) throw PermanentError("Version dates unavailable; map preserved");
        return after > before ? latest : Json();
    }
    // Installed revisions of the same map.
    std::vector<Map> otherRevisions(const Json& map, const std::string& hash) const {
        std::vector<Map> result;
        for (const auto& version : map.at("versions")) {
            const auto other = lower(version.at("hash").get<std::string>());
            const auto found = maps.find(other);
            if (other != hash && found != maps.end()) result.insert(result.end(), found->second.begin(), found->second.end());
        }
        return result;
    }
    // Tells the downloader what the following songs will need. Only details that
    // are already known are used, so this never waits.
    void planAhead(const std::vector<std::string>& hashes, size_t first, bool newest) {
        if (!opt.ahead) return;
        // Short of space, asking twice for what does not fit helps nobody.
        if (unfit) return ahead.plan(nextLists);
        auto urls = nextLists;
        for (size_t i = first; i < hashes.size() && i < first + 64 && urls.size() < nextLists.size() + opt.ahead; ++i) {
            const auto details = metadata.find("hash/" + hashes[i]);
            if ((!newest && present(hashes[i])) || details == metadata.end() || details->second.is_null()) continue;
            try {
                const auto version = newest ? newerVersion(details->second, hashes[i]) : versionOf(details->second, hashes[i]);
                if (version.is_null()) continue;
                const auto wanted = lower(version.at("hash").get<std::string>());
                if (present(wanted) || (updatesWait && !otherRevisions(details->second, wanted).empty())) continue;
                if (newest) {
                    const auto [entry, added] = pinnedAhead.try_emplace(hashes[i]);
                    if (added) entry->second = pinned(hashes[i]);
                    if (entry->second) continue;
                }
                const auto url = version.at("downloadURL").get<std::string>();
                if (permittedUrl(url)) urls.push_back(url);
            } catch (const std::exception&) {}
        }
        ahead.plan(urls);
    }
    void ensureSong(Json& song) {
        auto hash = songHash(song);
        if (!hash.empty() && song.contains("levelid")) song["levelid"] = "custom_level_" + hash;
        if (!hash.empty() && present(hash)) return;
        // A song BeatSaver no longer serves stays listed in the playlist; it must
        // not hold back the playlist, let alone the rest of the task.
        const auto unavailable = [&] { count("preserved_unavailable"); };
        auto map = lookup(hash, song.value("key", std::string()));
        if (map.is_null()) {
            if (hash.empty()) throw PermanentError("Unavailable key-only song has no loadable hash; playlist preserved");
            return unavailable();
        }
        const auto version = hash.empty() ? publishedVersion(map) : versionOf(map, hash);
        if (version.is_null()) {
            if (hash.empty()) throw PermanentError("Song has no published version; playlist preserved");
            return unavailable();
        }
        hash = lower(version.at("hash").get<std::string>());
        if (songHash(song).empty()) song["hash"] = hash;
        if (present(hash)) return;
        const auto old = otherRevisions(map, hash);
        try {
            install(version, old);
            if (opt.replaces) for (const auto& local : old) { superseded.insert(local.hash); metadata["hash/" + local.hash] = map; }
        }
        catch (Postponed& later) { if (!old.empty()) later.installed = old.front().hash; throw; }
        catch (const PermanentError&) { unavailable(); }
        catch (const HttpError& e) {
            if (e.status != 404 && e.status != 410) throw;
            unavailable();
        }
    }
    void playlist(const fs::path& path) {
        const auto before = parseJson(readText(path)); const auto url = syncUrl(before);
        if (url.empty()) return count("local_playlists");
        const auto key = "playlist " + path.string();
        if (guard.blocked(key)) throw PermanentError("Skipped: the game closed several times while updating this playlist.");
        Json after;
        try {
            const auto remote = fetchJson(url);
            const Guarded updating(guard, key);
            after = updatedPlaylist(before, remote, url);
        } catch (const HttpError& e) {
            if (e.status != 404 && e.status != 410) throw;
            return count("preserved_unavailable");
        }
        std::vector<std::string> missing;
        for (const auto& song : after.at("songs")) if (const auto hash = songHash(song); !hash.empty() && !present(hash)) missing.push_back(hash);
        prefetchMetadata(missing);
        size_t next = 0;
        std::exception_ptr problem; // one bad song must not hold back the others
        std::optional<Postponed> later;
        for (auto& song : after.at("songs")) {
            checkpoint();
            const auto hash = songHash(song);
            if (hash.empty() && !song.contains("key")) continue;
            if (next < missing.size() && hash == missing[next]) {
                progress("Downloading " + path.stem().string() + ": " + std::to_string(next + 1) + "/" + std::to_string(missing.size()));
                planAhead(missing, next++, false);
            }
            try { ensureSong(song); }
            catch (const OfflineError&) { throw; }
            catch (const Postponed& e) {
                later = e;
                // The list keeps the revision the player has. The other songs move on, so
                // that the ones they replace can go: a long list never needs room for both.
                if (!e.installed.empty()) {
                    song["hash"] = e.installed;
                    if (song.contains("levelid")) song["levelid"] = "custom_level_" + e.installed;
                }
            }
            catch (const std::exception&) {
                checkpoint();
                if (fs::exists(opt.state / "active.json")) throw;
                if (!problem) problem = std::current_exception();
            }
        }
        if (problem) std::rethrow_exception(problem);
        checkpoint();
        if (before != after) { auto tx = transaction(); tx["playlists"].push_back(playlistEdit(path, before, after)); commit(opt, tx); }
        count("updated_playlists");
        // Now that nothing asks for them. If this fails, the map check does it.
        for (const auto& hash : std::exchange(superseded, {})) try { if (present(hash)) checkMap(hash); }
            catch (const std::exception&) { checkpoint(); if (fs::exists(opt.state / "active.json")) throw; }
        if (later) throw *later;
    }
    void playlists() {
        std::vector<std::pair<fs::path, std::string>> pending;
        for (const auto& path : lists) {
            checkpoint();
            if (opt.includeItem && !opt.includeItem(true, path.string())) continue;
            std::string url;
            try { url = syncUrl(parseJson(readText(path))); } catch (const std::exception&) {}
            pending.emplace_back(path, permittedUrl(url) ? url : "");
        }
        for (size_t i = 0; i < pending.size(); ++i) {
            const auto& path = pending[i].first;
            checkpoint();
            if (opt.includeItem && !opt.includeItem(true, path.string())) continue;
            progress("Updating playlist: " + path.stem().string());
            nextLists.clear();
            for (size_t j = i; j < pending.size() && j < i + 3; ++j) if (!pending[j].second.empty()) nextLists.push_back(pending[j].second);
            if (opt.ahead) ahead.plan(nextLists);
            if (!nextLists.empty() && nextLists.front() == pending[i].second) nextLists.erase(nextLists.begin());
            try {
                playlist(path);
                if (opt.itemDone) opt.itemDone(true, path.string());
            } catch (const std::exception& e) { failed(true, path.string(), path, e); }
        }
        nextLists.clear();
    }
    // Playlists are parsed once per run, and again only when their file changes.
    const ListInfo& indexed(const fs::path& path) {
        const auto time = fs::last_write_time(path);
        auto& info = listIndex[path];
        if (info.valid && info.time == time) return info;
        info = {time, {}, true};
        const auto text = readText(path);
        // What no playlist mod can load cannot refer to any map either.
        try {
            const auto list = parseJson(text);
            for (const auto& song : list.at("songs")) if (auto hash = songHash(song); !hash.empty()) info.hashes.insert(std::move(hash));
            info.synced = !syncUrl(list).empty();
        } catch (const std::exception&) {}
        return info;
    }
    // A synced playlist pins its revisions: its source decides when they change, and
    // installing the new one before would only keep both on disk.
    bool pinned(const std::string& hash) {
        for (const auto& path : lists) if (const auto& info = indexed(path); info.synced && info.hashes.contains(hash)) return true;
        return false;
    }
    void checkMap(const std::string& hash) {
        const auto old = maps[hash];
        const auto map = lookup(hash);
        if (map.is_null()) return count("preserved_unavailable", static_cast<int>(old.size()));
        const auto version = newerVersion(map, hash);
        if (version.is_null() || opt.verifyOnly) {
            if (!version.is_null()) count("available_updates");
            // BeatSaver's hash excludes audio and extra assets. Only byte-identical trees are duplicates.
            std::vector<Retired> copies; std::map<std::string, fs::path> seen;
            if (old.size() > 1) for (const auto& local : old)
                if (const auto [twin, added] = seen.try_emplace(treeHash(local.path), local.path); !added) copies.push_back({local.path, twin->second});
            if (opt.verifyOnly) return count("exact_duplicates", static_cast<int>(copies.size()));
            if (copies.empty()) return;
            checkpoint(); queueRetirements(opt, copies);
            return count("removed_duplicates", static_cast<int>(copies.size()));
        }
        if (pinned(hash)) return;
        const auto newest = lower(version.at("hash").get<std::string>());
        const bool missing = !present(newest);
        auto tx = transaction();
        uint64_t bytes = 0;
        if (missing) { bytes = admitReplacement(old); tx["installs"].push_back(stageInstall(version)); }
        const fs::path kept = missing ? fs::path(tx["installs"][0]["path"].get<std::string>()) : maps[newest].front().path;
        for (const auto& path : lists) {
            if (!indexed(path).hashes.contains(hash)) continue;
            auto before = parseJson(readText(path)), after = before;
            for (auto& song : after.at("songs")) if (songHash(song) == hash) {
                song["hash"] = newest;
                if (song.contains("levelid")) song["levelid"] = "custom_level_" + newest;
            }
            if (before != after) tx["playlists"].push_back(playlistEdit(path, before, after));
        }
        if (missing || !tx["playlists"].empty()) commitStaged(tx);
        if (missing) {
            maps[newest].push_back({kept, newest});
            noteReplacement(old, bytes);
            count("installed_maps");
            if (opt.installed) opt.installed(newest, 0, 0);
        }
        std::vector<Retired> retired;
        for (const auto& local : old) retired.push_back({local.path, kept});
        queueRetirements(opt, retired);
        maps[hash].clear();
        count("updated_maps");
    }
    void updateMaps() {
        std::vector<std::string> hashes, wanted;
        for (const auto& [hash, _] : maps) hashes.push_back(hash);
        for (const auto& hash : mapBatch(std::move(hashes), opt.afterHash, opt.mapLimit))
            if (!opt.includeItem || opt.includeItem(false, hash)) {
                if (present(hash)) wanted.push_back(hash);
                else if (opt.itemDone) opt.itemDone(false, hash); // a playlist already replaced it
            }
        for (size_t i = 0; i < wanted.size(); ++i) {
            const auto& hash = wanted[i];
            checkpoint();
            if (opt.includeItem && !opt.includeItem(false, hash)) continue;
            // Advance even on unavailable/transient failures; retry on the next pass.
            // Persist before network work, so a killed process cannot starve later maps.
            if (opt.checkedHash) opt.checkedHash(hash);
            count("checked_maps");
            const auto path = maps[hash].front().path; progress("Checking map: " + path.filename().string());
            try {
                if (!metadata.contains("hash/" + hash))
                    prefetchMetadata({wanted.begin() + static_cast<std::ptrdiff_t>(i), wanted.begin() + static_cast<std::ptrdiff_t>(std::min(wanted.size(), i + 50))});
                if (!opt.verifyOnly) planAhead(wanted, i, true);
                checkMap(hash);
                if (opt.itemDone) opt.itemDone(false, hash);
            } catch (const std::exception& e) { failed(false, hash, path, e); }
            metadata.erase("hash/" + hash);
        }
    }
public:
    Worker(const Options& o, std::atomic_bool& c, const Download& d, const std::function<void(std::string)>& p)
        : opt(o), cancel(c), download(d), progress(p), guard(o.state),
          ahead(d, o.memoryBytes, archiveLimit, o.pause, [this](uint64_t size) { room(size); }) {}
    Json execute(bool playlistMode) {
        report["directory_sync_supported"] = storage::syncDirectory(opt.state);
        report["verify_only"] = opt.verifyOnly;
        if (opt.verifyOnly) require(!fs::exists(opt.state / "active.json"), "A change is half done; press Sync now to finish it before checking.");
        else { recover(opt); sweep(opt); }
        scan();
        if (!opt.verifyOnly) cleanArchive();
        for (const auto& item : retirements(opt.state)) try {
            replacedBytes += stampBytes(item.at("stamp")); replaced.insert(item.at("path").get<std::string>());
        } catch (const std::exception&) {}
        if (opt.inventory) {
            std::vector<std::string> hashes;
            for (const auto& [hash, _] : maps) hashes.push_back(hash);
            opt.inventory(lists, hashes);
        }
        const bool withPlaylists = playlistMode && !opt.verifyOnly;
        if (withPlaylists) playlists();
        if (!withPlaylists || opt.replaces) updateMaps();
        std::error_code ignored;
        for (const auto& root : opt.roots) fs::remove(workRoot(root), ignored); // only when empty
        report["cancelled"] = cancel.load(); return report;
    }
};
}
bool permittedUrl(const std::string& url) {
    if (!url.starts_with("https://") || url.size() > 4096 || url.find_first_of("\r\n\\\t ") != std::string::npos || url.find('\0') != std::string::npos) return false;
    const auto end = url.find_first_of("/?#", 8); const auto host = url.substr(8, end == std::string::npos ? end : end - 8);
    return !host.empty() && host.find_first_of("@:") == std::string::npos && host.front() != '.' && host.back() != '.';
}
std::string syncUrl(const Json& playlist) {
    if (playlist.contains("customData") && playlist["customData"].is_object()) {
        auto url = playlist["customData"].value("syncURL", std::string()); if (!url.empty()) return url;
    }
    return playlist.value("downloadURL", playlist.value("syncURL", std::string()));
}
Json updatedPlaylist(const Json& before, const Json& remote, const std::string& source) {
    require(remote.is_object() && remote.contains("playlistTitle") && remote["playlistTitle"].is_string() &&
            remote.contains("songs") && remote["songs"].is_array() && remote["songs"].size() <= 100000, "Server did not return a valid bplist");
    for (const auto* field : {"playlistAuthor", "playlistDescription", "image", "imageString"})
        require(!remote.contains(field) || remote[field].is_string(), "Invalid playlist metadata type");
    for (const auto& song : remote["songs"]) require(song.is_object() && (!songHash(song).empty() || keyValid(song.value("key", std::string())) || song.contains("levelid")), "Invalid playlist song");
    auto result = remote;
    // Keep only unknown local extension fields; all authoritative metadata (including cleared cover/description) comes from the source.
    const std::set<std::string> standard{"playlistTitle", "playlistAuthor", "playlistDescription", "songs", "image", "imageString", "customData", "downloadURL", "syncURL"};
    for (auto it = before.begin(); it != before.end(); ++it) if (!standard.contains(it.key()) && !result.contains(it.key())) result[it.key()] = it.value();
    if (!result.contains("customData") || !result["customData"].is_object()) result["customData"] = Json::object();
    if (before.contains("customData") && before["customData"].is_object())
        for (auto it = before["customData"].begin(); it != before["customData"].end(); ++it)
            if (it.key() != "syncURL" && !result["customData"].contains(it.key())) result["customData"][it.key()] = it.value();
    result["customData"]["syncURL"] = source;
    result.erase("downloadURL"); result.erase("syncURL"); return result;
}
Json publishedVersion(const Json& map) {
    Json result;
    for (const auto& v : map.at("versions")) if (v.value("state", std::string()) == "Published") {
        require(validHash(v.at("hash")) && v.contains("downloadURL"), "Invalid published version");
        if (result.is_null() || v.value("createdAt", std::string()) > result.value("createdAt", std::string())) result = v;
    }
    return result;
}
Json playlistEdit(const fs::path& file, const Json& before, const Json& after) { return {{"path", file.string()}, {"before", before}, {"after", after}}; }
uint64_t freeSpace(const Options& options, const fs::path& path) {
    return options.freeSpace ? options.freeSpace(path) : static_cast<uint64_t>(fs::space(path).available);
}
Json CrashGuard::load() const {
    try {
        if (fs::exists(file_)) if (auto data = Json::parse(readText(file_, 1024 * 1024)); data.is_object()) return data;
    } catch (const std::exception&) {}
    return Json::object();
}
void CrashGuard::save(const Json& value) const noexcept {
    // A full disk costs the protection, never the work.
    try { if (value.empty()) fs::remove(file_); else storage::writeJson(file_, value); } catch (const std::exception&) {}
}
int CrashGuard::attempts(const std::string& key) const {
    const auto data = load(); const auto found = data.find(key);
    return found != data.end() && found->is_number_integer() ? found->get<int>() : 0;
}
void CrashGuard::enter(const std::string& key) const noexcept { try { auto data = load(); data[key] = attempts(key) + 1; save(data); } catch (const std::exception&) {} }
void CrashGuard::leave(const std::string& key) const noexcept { try { auto data = load(); if (data.erase(key)) save(data); } catch (const std::exception&) {} }
void CrashGuard::forget() const noexcept { save(Json::object()); }
size_t applyRetirements(const fs::path& state) {
    const auto file = state / "retire.json";
    if (!fs::exists(file)) return 0;
    const CrashGuard guard(state);
    if (guard.blocked("retire")) { fs::remove(file); return 0; }
    const Guarded deleting(guard, "retire");
    size_t count = 0;
    // Anything that changed since it was queued stays; the next check sees it.
    for (const auto& item : retirements(state)) try {
        const fs::path path = item.at("path").get<std::string>(), replacement = item.at("replacement").get<std::string>(),
            root = item.at("root").get<std::string>();
        const auto& stamp = item.at("stamp");
        noLinks(path);
        require(beneath(path, root) && stamp.is_object(), "Old map escapes library");
        require(fs::is_directory(path) && replacement != path && completeMap(replacement), "Replacement missing");
        // Fewer files than were queued: an earlier start did not finish deleting it.
        const auto left = retireStamp(path);
        for (const auto& [name, value] : left.items()) require(stamp.contains(name) && stamp.at(name) == value, "Old map changed");
        // Without Info.dat it stops being a map at once; the rest is cleanup.
        if (const auto info = infoFile(path); !info.empty()) require(fs::remove(info), "Cannot remove old map");
        ++count;
        std::error_code ignored;
        fs::remove_all(path, ignored);
    } catch (const std::exception&) {}
    fs::remove(file);
    return count;
}
bool leftovers(const Options& options) {
    for (const auto* name : {"active.json", "task-cache", "task-history"}) if (fs::exists(options.state / name)) return true;
    for (const auto& root : options.roots) if (const auto work = workRoot(root); fs::is_directory(work))
        for (const auto& entry : fs::directory_iterator(work)) if (entry.path().filename().string().starts_with("stage-")) return true;
    return false;
}
void sweep(const Options& options) {
    // A journal owns its stage.
    if (fs::exists(options.state / "active.json")) return;
    std::error_code ignored;
    bool archive = false;
    for (const auto& root : options.roots) {
        const auto work = workRoot(root);
        if (!fs::is_directory(work)) continue;
        noLinks(work);
        for (const auto& entry : std::vector<fs::directory_entry>(fs::directory_iterator(work), fs::directory_iterator())) {
            const auto name = entry.path().filename().string();
            if (name.starts_with("stage-") && ownId(name.substr(6)) && !entry.is_symlink() && entry.is_directory()) fs::remove_all(entry.path(), ignored);
        }
        archive = archive || fs::exists(work / "archive");
        fs::remove(work, ignored); // only when empty
    }
    // Up to 0.5: downloaded ZIPs, one file per transaction and a copy of every task.
    for (const auto* name : {"task-cache", "task-history", "history"}) {
        const auto path = options.state / name;
        if (fs::is_symlink(fs::symlink_status(path)) || (name == std::string("history") && archive)) continue;
        fs::remove_all(path, ignored);
    }
    for (const auto& item : std::vector<fs::directory_entry>(fs::directory_iterator(options.state), fs::directory_iterator())) {
        const auto name = item.path().filename().string();
        if (item.is_symlink() || !item.is_regular_file()) continue;
        if ((name.starts_with("download-") && ownId(name.substr(9))) || abandonedWrite(name)) fs::remove(item.path(), ignored);
    }
    // Backups are one per playlist now; the numbered sets of older versions expire.
    if (const auto backups = options.state / "playlist-backups"; fs::is_directory(backups))
        for (const auto& item : std::vector<fs::directory_entry>(fs::directory_iterator(backups), fs::directory_iterator()))
            if (const auto name = item.path().filename().string(); !item.is_symlink() && item.is_directory() && ownId(name) &&
                ownAge(name) > std::chrono::hours(24 * 30)) fs::remove_all(item.path(), ignored);
    for (const auto& root : options.playlistRoots) {
        if (!fs::is_directory(root)) continue;
        for (const auto& item : std::vector<fs::directory_entry>(fs::directory_iterator(root), fs::directory_iterator()))
            if (!item.is_symlink() && item.is_regular_file() && abandonedWrite(item.path().filename().string())) fs::remove(item.path(), ignored);
    }
}
void recover(const Options& options) {
    noLinks(options.state);
    const auto file = options.state / "active.json";
    if (!fs::exists(file)) return;
    if (options.beforeMutation) options.beforeMutation();
    const CrashGuard guard(options.state);
    const bool hopeless = guard.blocked("recover");
    const Guarded recovering(guard, "recover");
    if (!hopeless) {
        Json tx;
        try {
            tx = parseJson(readText(file, 256ULL * 1024 * 1024));
            applyTransaction(options, tx, true);
            return;
        } catch (const std::exception&) {}
        // The next check does again whatever this drops.
        try { discard(options, tx); } catch (const std::exception&) {}
    }
    require(!fs::exists(file) || fs::remove(file), "Cannot finish transaction journal");
}
void commit(const Options& options, const Json& tx) {
    require(!fs::exists(options.state / "active.json"), "Unrecovered transaction");
    validateTransaction(options, tx); fs::create_directories(options.state);
    require(tx.dump().size() <= 256ULL * 1024 * 1024, "Transaction too large to recover safely");
    if (options.beforeMutation) options.beforeMutation();
    storage::writeJson(options.state / "active.json", tx); boundary(options, "journal"); applyTransaction(options, tx, false);
}
Json run(const Options& options, bool playlists, std::atomic_bool& cancel, const Download& download, const std::function<void(std::string)>& progress) {
    require(!options.roots.empty(), "No SongCore library configured");
    for (const auto& root : options.roots) require(!inRoots(workRoot(root), options.roots), "Overlapping SongCore roots would expose archives");
    fs::create_directories(options.state);
    return Worker(options, cancel, download, progress).execute(playlists);
}
}
