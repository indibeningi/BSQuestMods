#include "virtual_library.hpp"
#include "map_codec.hpp"
#include "restore.hpp"
#include "storage.hpp"
#include "map_files.hpp"
#include "parallel.hpp"
#include "retarget.hpp"
#include "work_error.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <set>
#include <thread>

namespace qmc::virtualmap {
// Every map folder directly under a root, without reading audio.
std::vector<fs::path> mapFolders(const std::vector<fs::path>& roots, std::atomic_bool& cancel) {
    std::vector<fs::path> folders;
    std::set<fs::path> seen;
    for (const auto& root : roots) {
        if (fs::exists(root / "Info.dat") || fs::exists(root / "info.dat")) {
            if (seen.insert(fs::canonical(root)).second) folders.push_back(root);
            continue;
        }
        for (const auto& entry : fs::directory_iterator(root)) {
            backgroundCheckpoint(cancel);
            if (!entry.is_directory() || entry.is_symlink()) continue;
            const auto& path = entry.path();
            if (!fs::exists(path / "Info.dat") && !fs::exists(path / "info.dat")) continue;
            if (seen.insert(fs::canonical(path)).second) folders.push_back(path);
        }
    }
    std::sort(folders.begin(), folders.end());
    return folders;
}
namespace {
using Json = nlohmann::json;
constexpr std::size_t hashesPerRequest = 50;
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
// Only BeatSaver's CDN hosts, whatever the server metadata says.
bool cdnUrl(const std::string& url) {
    return (url.starts_with("https://cdn.beatsaver.com/") || url.starts_with("https://r2cdn.beatsaver.com/") ||
            url.starts_with("https://cfcdn.beatsaver.com/") || url.starts_with("https://eu.cdn.beatsaver.com/") ||
            url.starts_with("https://na.cdn.beatsaver.com/")) &&
           url.find_first_of("\r\n\\@ ", 8) == std::string::npos;
}
struct LocalMap {
    fs::path directory;
    std::string name, hash;
};
Json report(const char* operation) {
    return {{"operation", operation}, {"maps", 0}, {"data_files", 0}, {"songs", 0}, {"covers", 0}, {"saved_bytes", 0LL},
            {"converted", 0}, {"restored", 0}, {"unfinished", Json::array()}, {"offline", false},
            {"low_disk", false}, {"not_published", 0}, {"crash_skipped", 0}, {"errors", 0}, {"rows", Json::array()}, {"cancelled", false}, {"retry_pending", false}};
}
void add(Json& value, const char* key, long long amount = 1) { value[key] = value[key].get<long long>() + amount; }
void note(Json& value, const fs::path& directory, const std::string& status, const std::string& detail = {}) {
    if (status == "error") {
        add(value, "errors");
        if (!value.contains("first_error")) value["first_error"] = detail;
    }
    if (value["rows"].size() < 2000) value["rows"].push_back({{"map", directory.filename().string()}, {"status", status}, {"detail", detail}});
}
Json mapInfo(const fs::path& directory) {
    auto info = directory / "Info.dat";
    if (!fs::exists(info)) info = directory / "info.dat";
    std::ifstream file(info, std::ios::binary);
    return Json::parse(std::string(std::istreambuf_iterator<char>(file), {}), nullptr, true, true);
}
}

fs::path coverPath(const fs::path& directory) {
    const auto data = mapInfo(directory);
    const auto name = data.value("_coverImageFilename", data.value("coverImageFilename", std::string()));
    if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\") != std::string::npos) return {};
    const auto path = directory / name;
    return fs::is_regular_file(path) && !fs::is_symlink(path) ? path : fs::path();
}
std::string mapTitle(const fs::path& directory) {
    try {
        const auto data = mapInfo(directory);
        const auto name = data.contains("_songName") ? data.value("_songName", std::string())
                                                     : data.value("song", Json::object()).value("title", std::string());
        if (!name.empty()) return name;
    } catch (const std::exception&) {}
    return directory.filename().string();
}

std::string songZipUrl(const std::string& hash) { return "https://r2cdn.beatsaver.com/" + hash + ".zip"; }

namespace {
// Rate limits and server hiccups are transient; do not drop the whole pass.
std::vector<std::uint8_t> askServer(const std::string& url, const Fetch& fetch, std::atomic_bool& cancel, bool background) {
    const auto checkpoint = [&] {
        if (background) backgroundCheckpoint(cancel);
        else if (cancel) throw std::runtime_error("Song load cancelled");
    };
    checkpoint();
    for (int attempt = 1;; ++attempt) {
        try { return fetch(url, 16 * 1024 * 1024, cancel); }
        catch (const RetryableError&) {
            if (attempt >= 4) throw;
            for (int tick = 0; tick < attempt * 50; ++tick) {
                checkpoint();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        }
    }
}
}
std::map<std::string, Published> published(const std::vector<std::string>& hashes, const Fetch& fetch, std::atomic_bool& cancel,
                                          bool background) {
    std::map<std::string, Published> result;
    for (std::size_t first = 0; first < hashes.size(); first += hashesPerRequest) {
        const auto count = std::min(hashesPerRequest, hashes.size() - first);
        std::string url = "https://api.beatsaver.com/maps/hash/";
        for (std::size_t i = 0; i < count; ++i) url += (i ? "," : "") + hashes[first + i];
        const auto bytes = askServer(url, fetch, cancel, background);
        if (bytes.empty()) continue; // 404: a single unknown hash
        const auto response = Json::parse(bytes.begin(), bytes.end());
        auto take = [&](const Json& map, const std::string& hash) {
            if (!map.is_object() || !map.contains("versions")) return;
            for (const auto& version : map.at("versions")) {
                if (lower(version.value("hash", std::string())) != hash) continue;
                Published entry{version.value("downloadURL", std::string())};
                if (cdnUrl(entry.zipUrl)) result[hash] = entry;
            }
        };
        if (count == 1) take(response, hashes[first]);
        else for (std::size_t i = 0; i < count; ++i)
            if (response.contains(hashes[first + i])) take(response.at(hashes[first + i]), hashes[first + i]);
    }
    return result;
}

namespace {
std::vector<std::uint8_t> zipFrom(const std::string& url, const Fetch& fetch, std::atomic_bool& cancel, bool background) {
    // Several downloads share the memory the game has left.
    constexpr std::size_t usual = 64ULL * 1024 * 1024;
    static std::timed_mutex large;
    if (!background) return fetch(url, maximumSongZip, cancel);
    try { return fetch(url, usual, cancel); }
    catch (const TooLarge&) {
        std::unique_lock lock(large, std::defer_lock);
        while (!lock.try_lock_for(std::chrono::milliseconds(50))) backgroundCheckpoint(cancel);
        return fetch(url, maximumSongZip, cancel);
    }
}
}
std::vector<std::uint8_t> downloadZip(const std::string& hash, const Fetch& fetch, std::atomic_bool& cancel, bool background) {
    auto zip = zipFrom(songZipUrl(hash), fetch, cancel, background);
    if (!zip.empty()) return zip;
    // The usual CDN name is missing: ask where this version lives now.
    const auto found = published({hash}, fetch, cancel, background);
    if (!found.contains(hash)) throw NotPublished("This map version is no longer on BeatSaver");
    zip = zipFrom(found.at(hash).zipUrl, fetch, cancel, background);
    if (zip.empty()) throw NotPublished("BeatSaver no longer serves this map's ZIP");
    return zip;
}
std::vector<std::uint8_t> downloadSong(const std::string& hash, const Fetch& fetch, std::atomic_bool& cancel, bool background) {
    return songFromZip(downloadZip(hash, fetch, cancel, background), hash);
}
std::vector<std::uint8_t> songFromNewerVersion(const std::string& hash, const Json& record, const Fetch& fetch, std::atomic_bool& cancel) {
    if (record.is_null() || !record.contains("original_sha256")) return {};
    const auto answer = askServer("https://api.beatsaver.com/maps/hash/" + hash, fetch, cancel, true);
    if (answer.empty()) return {};
    const auto map = Json::parse(answer.begin(), answer.end());
    for (const auto& version : map.value("versions", Json::array())) {
        const auto url = version.value("downloadURL", std::string());
        if (lower(version.value("hash", std::string())) == hash || !cdnUrl(url)) continue;
        const auto zip = zipFrom(url, fetch, cancel, true);
        if (zip.empty()) continue;
        auto song = matchingFile(zip, record.at("original_bytes").get<std::uintmax_t>(), record.at("original_sha256").get<std::string>(), cancel);
        if (!song.empty()) return song;
    }
    return {};
}

namespace {
void unfinished(Json& value, const fs::path& directory) {
    value["unfinished"].push_back(directory.string());
    value["retry_pending"] = true;
}
// Compressed data and a small cover, whatever happens to the audio. Offline.
void packMap(const fs::path& directory, const CoverEncoder& encoder, std::atomic_bool& cancel, Json& result) {
    const auto change = compressData(directory, cancel);
    add(result, "data_files", static_cast<long long>(change.files));
    add(result, "saved_bytes", change.bytes);
    // The cover is a convenience: keep the original on any problem.
    try {
        const auto cover = encoder ? coverPath(directory) : fs::path();
        if (cover.empty()) return;
        const auto before = fs::file_size(cover);
        if (before <= 64 * 1024 || before > 32 * 1024 * 1024) return;
        std::ifstream in(cover, std::ios::binary);
        const std::vector<std::uint8_t> original{std::istreambuf_iterator<char>(in), {}};
        in.close();
        const auto image = encoder(original);
        if (image.size() < 3 || image[0] != 0xff || image[1] != 0xd8 || image.size() >= before) return;
        replaceFile(cover, image.data(), image.size(), cancel);
        add(result, "covers");
        add(result, "saved_bytes", static_cast<long long>(before - image.size()));
    } catch (const RetryableError&) {
        throw;
    } catch (const std::exception& error) {
        if (cancel) throw;
        note(result, directory, "kept", std::string("Original cover kept: ") + error.what());
    }
}
// Song and previews: what installing a streamed song changes.
std::int64_t usedBy(const fs::path& directory) {
    auto bytes = static_cast<std::int64_t>(fs::file_size(songAudioPath(directory)));
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.is_regular_file() && entry.path().filename().string().starts_with(previewPrefix)) bytes += static_cast<std::int64_t>(entry.file_size());
    return bytes;
}
void compressSong(const fs::path& directory, const Conversion& conversion, const Fetch& fetch, std::atomic_bool& cancel, Json& result) {
    const auto key = directory.string();
    const auto stage = [&](bool downloading, double fraction) {
        if (conversion.board) conversion.board->update(key, downloading ? Work::downloading : Work::encoding, fraction);
    };
    auto options = conversion.audio;
    options.apply = true;
    options.minifyJson = false;
    RunHooks hooks;
    hooks.stage = stage;
    // A streamed song goes from its download straight to the new setting, so
    // both modes can be switched at will without room for the original.
    const auto audio = songAudioPath(directory);
    if (const auto marker = readMarker(audio)) {
        const auto before = usedBy(directory);
        requireSpace(directory, static_cast<std::uintmax_t>(double(marker->samples) / marker->rate * options.bitrateKbps * 1000 / 8 * 1.25));
        stage(true, 0);
        const auto original = downloadSong(marker->mapHash, fetch, cancel, true);
        const auto installed = installFromOriginal(directory, audio, original, options, hooks, cancel);
        removePreviews(directory);
        add(result, "restored");
        if (installed.encoded) add(result, "converted");
        add(result, "saved_bytes", before - usedBy(directory));
        return;
    }
    removePreviews(directory);
    if (conversion.retarget) hooks.original = [&](const fs::path& map, std::atomic_bool& stop) {
        const auto hash = mapHash(map, &stop);
        try { return downloadSong(hash, fetch, stop, true); }
        catch (const NotPublished&) {
            const auto name = fs::canonical(songAudioPath(map)).lexically_relative(fs::canonical(map)).generic_string();
            auto song = songFromNewerVersion(hash, originalRecord(map, name, &stop), fetch, stop);
            if (song.empty()) throw;
            return song;
        }
    };
    const auto part = qmc::run(directory, options, cancel, {}, hooks);
    for (const auto& row : part.at("files"))
        if (row.value("status", std::string()) == "kept") {
            add(result, "not_published");
            note(result, directory, "kept", "Original not available: current audio kept");
        }
    if (part.value("network_failed", false)) result["network_failed"] = true;
    if (part.value("low_disk", false)) result["low_disk"] = true;
    add(result, "converted", part.value("converted_audio", 0LL));
    add(result, "saved_bytes", part.value("saved_bytes", 0LL));
    if (part.value("errors", 0)) note(result, directory, "error", part.value("first_error", std::string("Unknown error")));
    if (part.value("retry_pending", false)) unfinished(result, directory);
}
Json convertFolders(const std::vector<fs::path>& folders, const Conversion& conversion, const Fetch& fetch, std::atomic_bool& cancel,
                    const Progress& progress) {
    auto result = report("convert");
    std::vector<LocalMap> candidates;
    result["maps"] = folders.size();
    // What each map added to the totals decides how it is shown.
    struct Mark { long long saved, errors, kept; };
    const auto mark = [&] {
        return Mark{result["saved_bytes"].get<long long>(), result["errors"].get<long long>(), result["not_published"].get<long long>()};
    };
    const auto show = [&](const fs::path& directory, const Mark& before) {
        if (!conversion.board) return;
        const auto now = mark();
        const auto outcome = now.errors > before.errors ? Work::failed : now.kept > before.kept ? Work::kept : Work::done;
        std::string detail;
        if (outcome != Work::done && !result["rows"].empty()) detail = result["rows"].back().value("detail", std::string());
        conversion.board->finish(directory.string(), outcome, now.saved - before.saved, detail);
    };
    for (std::size_t i = 0; i < folders.size(); ++i) {
        backgroundCheckpoint(cancel);
        const auto& directory = folders[i];
        if (progress) progress("Compressing " + std::to_string(i + 1) + "/" + std::to_string(folders.size()));
        const auto before = mark();
        const auto queued = candidates.size();
        if (conversion.guard && conversion.guard->blocked(directory)) {
            const auto reason = "Skipped: the game closed " + std::to_string(CrashGuard::limit) + " times on this map";
            add(result, "crash_skipped");
            note(result, directory, "kept", reason);
            if (conversion.board) conversion.board->finish(directory.string(), Work::kept, 0, reason);
            continue;
        }
        if (conversion.board) conversion.board->update(directory.string(), Work::compressing);
        {
            const CrashGuard::Watch watch(conversion.guard, {&directory, 1});
            try {
                removeLeftovers(directory);
                packMap(directory, conversion.cover, cancel, result);
                if (conversion.mode == Mode::local) compressSong(directory, conversion, fetch, cancel, result);
                else if (!readMarker(songAudioPath(directory)))
                    candidates.push_back({directory, directory.filename().string(), mapHash(directory, &cancel)});
            } catch (const std::exception& error) {
                if (cancel) throw;
                if (const auto* transient = dynamic_cast<const RetryableError*>(&error)) {
                    unfinished(result, directory);
                    if (transient->reason == WorkFailure::network) result["network_failed"] = true;
                    if (transient->reason == WorkFailure::space) result["low_disk"] = true;
                } else if (isTransient(error)) unfinished(result, directory);
                note(result, directory, "error", error.what());
            }
        }
        // Streaming candidates are finished once their audio has been dealt with.
        if (candidates.size() == queued) show(directory, before);
        backgroundCheckpoint(cancel);
    }
    // Delete audio only for versions the server confirms right now.
    for (std::size_t first = 0; first < candidates.size(); first += hashesPerRequest) {
        backgroundCheckpoint(cancel);
        const auto count = std::min(hashesPerRequest, candidates.size() - first);
        std::vector<std::string> hashes;
        for (std::size_t i = 0; i < count; ++i) hashes.push_back(candidates[first + i].hash);
        if (progress) progress("Removing audio " + std::to_string(first + 1) + "/" + std::to_string(candidates.size()));
        std::map<std::string, Published> available;
        try { available = published(hashes, fetch, cancel); }
        catch (const std::exception& error) {
            if (cancel) throw;
            for (std::size_t i = first; i < candidates.size(); ++i) unfinished(result, candidates[i].directory);
            result["offline"] = true;
            note(result, candidates[first].directory, "error", std::string("BeatSaver is not responding: ") + error.what());
            break;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto& map = candidates[first + i];
            const auto before = mark();
            if (!available.contains(map.hash)) {
                add(result, "not_published");
                note(result, map.directory, "kept", "Not on BeatSaver: audio kept");
                show(map.directory, before);
                continue;
            }
            try {
                const auto removed = removeSong(map.directory, map.hash, cancel);
                add(result, "songs", static_cast<long long>(removed.files));
                add(result, "saved_bytes", removed.bytes);
            } catch (const std::exception& error) {
                if (cancel) throw;
                if (const auto* transient = dynamic_cast<const RetryableError*>(&error)) {
                    unfinished(result, map.directory);
                    if (transient->reason == WorkFailure::space) result["low_disk"] = true;
                } else if (isTransient(error)) unfinished(result, map.directory);
                note(result, map.directory, "error", error.what());
            }
            show(map.directory, before);
        }
    }
    return result;
}

std::int64_t stampOf(const fs::path& path) {
    std::error_code error;
    const auto time = fs::last_write_time(path, error);
    return error ? 0 : static_cast<std::int64_t>(time.time_since_epoch().count());
}
// True once nothing in the folder has been written for `settle`.
bool settled(const fs::path& directory, std::chrono::seconds settle) {
    if (settle.count() <= 0) return true;
    const auto limit = fs::file_time_type::clock::now() - settle;
    std::error_code error;
    if (fs::last_write_time(directory, error) > limit || error) return false;
    for (const auto& entry : fs::directory_iterator(directory, error))
        if (entry.last_write_time(error) > limit || error) return false;
    return !error;
}
}

Ledger::Ledger(fs::path path) : file(std::move(path)) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    const auto data = Json::parse(in, nullptr, false);
    if (!data.is_object()) return;
    known = true;
    full = data.contains("full_pass");
    for (const auto& [key, value] : data.items())
        if (value.is_number_integer()) seen[key] = value.get<std::int64_t>();
}

std::vector<fs::path> Ledger::pending(const std::vector<fs::path>& roots, std::chrono::seconds settle, std::atomic_bool& cancel) const {
    std::vector<fs::path> result;
    for (const auto& root : roots) {
        std::error_code error;
        // A missing root is normal: SongCore lists folders that may not exist.
        for (const auto& entry : fs::directory_iterator(root, error)) {
            backgroundCheckpoint(cancel);
            if (!entry.is_directory() || entry.is_symlink()) continue;
            const auto& path = entry.path();
            const auto found = seen.find(path.string());
            if (found != seen.end() && found->second == stampOf(path)) continue;
            if (!fs::exists(path / "Info.dat") && !fs::exists(path / "info.dat")) continue;
            if (settled(path, settle)) result.push_back(path);
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

void Ledger::record(const fs::path& directory) { seen[directory.string()] = stampOf(directory); }

void Ledger::baseline(const std::vector<fs::path>& roots, std::atomic_bool& cancel) {
    for (const auto& directory : pending(roots, std::chrono::seconds(0), cancel)) record(directory);
    known = true;
}

void Ledger::beginFullPass() {
    seen.clear();
    known = full = true;
}

void Ledger::save() const {
    fs::create_directories(file.parent_path());
    auto data = Json(seen);
    if (data.is_null()) data = Json::object();
    if (full) data["full_pass"] = true;
    storage::writeJson(file, data);
}

Plan planConversion(const std::vector<fs::path>& folders, const Conversion& conversion, std::atomic_bool& cancel,
                    const Progress& progress) {
    Plan plan;
    std::vector<fs::path> batch;
    std::optional<CrashGuard::Watch> watch;
    std::size_t watchedUntil = 0;
    std::set<fs::path> suspects;
    if (conversion.guard) for (const auto& map : folders) if (conversion.guard->suspect(map)) suspects.insert(map);
    for (std::size_t i = 0; i < folders.size(); ++i) {
        backgroundCheckpoint(cancel);
        const auto& directory = folders[i];
        if (conversion.guard && conversion.guard->blocked(directory)) continue;
        if (progress) progress("Checking " + std::to_string(i + 1) + "/" + std::to_string(folders.size()));
        BoardItem item{directory.string(), directory.filename().string()};
        // Never opened here: this is not where its turn comes alone.
        if (suspects.contains(directory)) { plan.items.push_back(std::move(item)); continue; }
        // Noted in groups, because looking at a map is much faster than noting it.
        if (!watch || i >= watchedUntil) {
            watch.reset();
            batch.clear();
            for (watchedUntil = i; watchedUntil < folders.size() && batch.size() < 25; ++watchedUntil)
                if (!suspects.contains(folders[watchedUntil])) batch.push_back(folders[watchedUntil]);
            watch.emplace(conversion.guard, batch);
        }
        try {
            item.name = mapTitle(directory);
            const auto audio = songAudioPath(directory);
            const auto marker = readMarker(audio);
            const auto bytes = fs::file_size(audio);
            if (conversion.mode == Mode::streaming) {
                if (marker) continue;
                plan.savedBytes += static_cast<std::int64_t>(bytes);
            } else if (marker) {
                item.weight = marker->rate ? double(marker->samples) / marker->rate : 1.0;
                const auto estimate = item.weight * conversion.audio.bitrateKbps * 1000 / 8;
                ++plan.download;
                plan.downloadBytes += marker->removedBytes;
                plan.savedBytes -= static_cast<std::int64_t>(estimate);
            } else {
                const auto song = inspect(audio, false, &cancel);
                const auto action = planSong(song, bytes, conversion.audio);
                if (action.action == SongAction::none) continue;
                if (action.action == SongAction::retarget) {
                    if (!conversion.retarget) continue;
                    ++plan.download;
                    // The original's size was noted; otherwise assume the usual 192 kbps.
                    const auto record = originalRecord(directory, audio.filename().generic_string(), &cancel);
                    plan.downloadBytes += record.is_null() ? std::uintmax_t(song.seconds * 192000 / 8)
                                                           : record.value("original_bytes", std::uintmax_t(0));
                } else ++plan.encode;
                item.weight = song.seconds;
                plan.savedBytes += static_cast<std::int64_t>(bytes) - static_cast<std::int64_t>(action.estimate);
            }
        } catch (const std::exception&) {
            if (cancel) throw;
            // Listed anyway, so that its error shows when its turn comes.
        }
        plan.items.push_back(std::move(item));
    }
    return plan;
}

CrashGuard::CrashGuard(fs::path path) : file(std::move(path)) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return;
    const auto data = Json::parse(in, nullptr, false);
    if (!data.is_object()) return;
    for (const auto& [map, count] : data.items())
        if (count.is_number_integer()) attempts[map] = count.get<int>();
}
bool CrashGuard::blocked(const fs::path& map) const {
    std::lock_guard lock(mutex);
    const auto found = attempts.find(map.string());
    return found != attempts.end() && found->second >= limit;
}
bool CrashGuard::suspect(const fs::path& map) const {
    std::lock_guard lock(mutex);
    return attempts.contains(map.string());
}
std::size_t CrashGuard::suspectsFirst(std::vector<fs::path>& maps) const {
    return static_cast<std::size_t>(std::stable_partition(maps.begin(), maps.end(), [&](const auto& map) { return suspect(map); }) - maps.begin());
}
void CrashGuard::enter(std::span<const fs::path> maps) {
    std::lock_guard lock(mutex);
    for (const auto& map : maps) ++attempts[map.string()];
    save();
}
void CrashGuard::leave(std::span<const fs::path> maps) noexcept {
    std::lock_guard lock(mutex);
    std::size_t erased = 0;
    for (const auto& map : maps) erased += attempts.erase(map.string());
    if (erased) save();
}
void CrashGuard::forget() noexcept {
    std::lock_guard lock(mutex);
    if (!attempts.empty()) { attempts.clear(); save(); }
}
void CrashGuard::save() const noexcept {
    // A full disk costs the protection, never the conversion. It guards against
    // the game closing, not the headset, so there is no need to wait for storage.
    try {
        fs::create_directories(file.parent_path());
        auto data = Json::object();
        for (const auto& [map, count] : attempts) data[map] = count;
        auto temporary = file;
        temporary += ".tmp";
        {
            std::ofstream out(temporary, std::ios::binary);
            out << data.dump();
            out.close();
            if (!out) return;
        }
        storage::replace(temporary, file);
    } catch (...) {}
}

bool hasConvertedMaps(const std::vector<fs::path>& roots, std::atomic_bool& cancel) {
    std::error_code error;
    for (const auto& root : roots)
        for (const auto& map : fs::directory_iterator(root, error)) {
            if (cancel) return false;
            if (!map.is_directory(error) || map.is_symlink(error)) continue;
            for (const auto& entry : fs::directory_iterator(map.path(), error)) {
                try {
                    const auto name = lower(entry.path().filename().string());
                    if (name.starts_with(previewPrefix)) return true;
                    if (name.ends_with(".dat") && name != "info.dat" && entry.is_regular_file() &&
                        codec::isCompressedFile(entry.path()))
                        return true;
                } catch (const std::exception&) {}  // an unreadable file proves nothing
            }
        }
    return false;
}

Json keepConverted(const std::vector<fs::path>& roots, Ledger& ledger, const Conversion& conversion, const Fetch& fetch,
                   std::atomic_bool& cancel, Progress progress, std::chrono::seconds settle) {
    auto total = report("convert");
    // Converting the whole library is only ever asked for with clear().
    if (ledger.unknown()) {
        ledger.baseline(roots, cancel);
        ledger.save();
        return total;
    }
    auto folders = ledger.pending(roots, settle, cancel);
    auto current = conversion;
    // New or changed maps are compressed; applying a new setting to everything
    // (and downloading for it) has to be asked for.
    current.retarget = conversion.retarget && ledger.fullPass();
    struct Shown {
        ProgressBoard* board;
        ~Shown() { if (board) board->end(); }
    } shown{nullptr};
    if (current.board && !folders.empty()) {
        current.board->begin(planConversion(folders, current, cancel, progress).items);
        shown.board = current.board;
    }
    // Maps the game did not come back from go first and alone.
    const auto suspects = current.guard ? current.guard->suspectsFirst(folders) : 0;
    std::vector<std::span<const fs::path>> batches;
    for (std::size_t i = 0; i < suspects; ++i) batches.emplace_back(&folders[i], 1);
    const auto size = conversion.mode == Mode::local ? std::size_t(1) : hashesPerRequest;
    for (auto first = suspects; first < folders.size(); first += size)
        batches.emplace_back(&folders[first], std::min(size, folders.size() - first));

    std::mutex mutex;  // everything below is shared by the workers
    unsigned networkFailures = 0;
    std::size_t started = 0;
    // The record is written now and then: redoing a few seconds of work after a
    // crash is harmless.
    auto saved = std::chrono::steady_clock::now();
    const auto work = [&](std::size_t index) {
        const std::vector<fs::path> batch(batches[index].begin(), batches[index].end());
        if (progress) {
            std::lock_guard lock(mutex);
            started += batch.size();
            progress("Converting " + std::to_string(started) + "/" + std::to_string(folders.size()) + "\n" + batch.front().filename().string());
        }
        const auto part = convertFolders(batch, current, fetch, cancel, {});
        std::lock_guard lock(mutex);
        for (const auto* key : {"maps", "data_files", "songs", "covers", "saved_bytes", "converted", "restored", "not_published", "crash_skipped", "errors"})
            add(total, key, part.at(key).get<long long>());
        for (const auto& row : part.at("rows"))
            if (total["rows"].size() < 2000) total["rows"].push_back(row);
        if (part.contains("first_error") && !total.contains("first_error")) total["first_error"] = part["first_error"];
        if (part.at("low_disk").get<bool>()) total["low_disk"] = true;
        std::set<std::string> left;
        for (const auto& path : part.at("unfinished")) left.insert(path.get<std::string>());
        for (const auto& directory : batch)
            if (!left.contains(directory.string())) ledger.record(directory);
        if (std::chrono::steady_clock::now() - saved > std::chrono::seconds(20)) {
            ledger.save();
            saved = std::chrono::steady_clock::now();
        }
        if (!left.empty()) total["retry_pending"] = true;
        // Without Internet every download would wait for its own timeout.
        if (part.value("network_failed", false)) ++networkFailures;
        else if (part.at("converted").get<long long>() || part.at("restored").get<long long>()) networkFailures = 0;
        if (part.at("offline").get<bool>() || networkFailures >= 3) {
            total["offline"] = true;
            total["retry_pending"] = true;
            return false;
        }
        return true;
    };
    try {
        bool proceed = true;
        for (std::size_t i = 0; i < suspects && proceed; ++i) proceed = work(i);
        if (proceed) forEachParallel(batches.size() - suspects, current.workers, [&](std::size_t i) { return work(suspects + i); });
    } catch (...) {
        // Stopping must not forget what was already done.
        try { ledger.save(); } catch (const std::exception&) {}
        throw;
    }
    const bool finished = ledger.fullPass() && ledger.pending(roots, std::chrono::seconds(0), cancel).empty();
    if (finished) ledger.endFullPass();
    if (finished || !folders.empty()) ledger.save();
    return total;
}

Json convert(const std::vector<fs::path>& roots, const Conversion& conversion, const Fetch& fetch, std::atomic_bool& cancel, Progress progress) {
    return convertFolders(mapFolders(roots, cancel), conversion, fetch, cancel, progress);
}
}
