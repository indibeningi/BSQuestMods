#include "restore_library.hpp"
#include "map_codec.hpp"
#include "map_files.hpp"
#include "parallel.hpp"
#include "restore.hpp"
#include "retarget.hpp"
#include "work_error.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace qmc {
namespace {
using Json = nlohmann::json;
constexpr double usualKbps = 192;  // of a BeatSaver song whose size was not noted

void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

// A song that is not the original, whether or not the game can read it alone.
struct Song {
    fs::path path;
    std::string name;  // as the ZIP calls it
    std::optional<virtualmap::Song> marker;
    AudioInfo info;    // of what is there now; only the length for a marker
    std::uintmax_t bytes = 0, originalBytes = 0;
    Json record;       // what was noted about the original
    bool needsMod() const { return marker || info.codec == "opus"; }
};
std::vector<Song> replacedSongs(const fs::path& directory) {
    std::vector<Song> songs;
    const auto base = fs::canonical(directory);
    const auto notes = originalNotes(directory);
    for (const auto& path : audioFiles(directory)) {
        Song song{path, path.lexically_relative(base).generic_string()};
        song.bytes = fs::file_size(path);
        song.marker = virtualmap::readMarker(path);
        if (song.marker) {
            song.info.channels = static_cast<int>(song.marker->channels);
            song.info.sampleRate = song.marker->rate;
            song.info.samples = static_cast<std::int64_t>(song.marker->samples);
            song.info.seconds = double(song.info.samples) / song.info.sampleRate;
        } else {
            song.info = inspect(path);
            if (song.info.codec != "opus" && song.info.previousTarget <= 0) continue;
        }
        if (!notes.is_null() && notes.at("files").contains(song.name)) song.record = notes.at("files").at(song.name);
        song.originalBytes = song.record.is_null() ? static_cast<std::uintmax_t>(song.info.seconds * usualKbps * 1000 / 8)
                                                   : song.record.value("original_bytes", std::uintmax_t(0));
        songs.push_back(std::move(song));
    }
    return songs;
}

// Space promised to the workers, so that several maps that fit one by one do
// not fill the disk together.
class SpaceBudget {
    const RestoreOptions& options;
    std::mutex mutex;
    std::condition_variable changed;
    std::uintmax_t reserved = 0;
    unsigned holders = 0;
public:
    explicit SpaceBudget(const RestoreOptions& value) : options(value) {}
    class Lease {
        SpaceBudget& budget;
        std::uintmax_t amount = 0;
        bool held = false;
    public:
        explicit Lease(SpaceBudget& value) : budget(value) {}
        ~Lease() { release(); }
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        void release() {
            if (!held) return;
            std::lock_guard lock(budget.mutex);
            budget.reserved -= amount;
            --budget.holders;
            held = false;
            budget.changed.notify_all();
        }
        // Gives back what it had first: two maps never wait for each other.
        void hold(const fs::path& directory, std::uintmax_t bytes, std::atomic_bool& cancel) {
            release();
            std::unique_lock lock(budget.mutex);
            for (;;) {
                require(!cancel, "Cancelled while waiting for space");
                const auto free = budget.options.availableSpace ? budget.options.availableSpace(directory) : fs::space(directory).available;
                if (free >= budget.options.reserveBytes + budget.reserved + bytes) break;
                if (!budget.holders) throw RetryableError(WorkFailure::space, "Not enough free space to restore this map");
                budget.changed.wait_for(lock, std::chrono::milliseconds(50));
            }
            budget.reserved += amount = bytes;
            ++budget.holders;
            held = true;
        }
    };
};

// Whether a downloaded song is the one that was replaced.
bool isOriginal(const Song& song, std::span<const std::uint8_t> bytes) {
    if (!song.record.is_null() && song.record.contains("original_sha256"))
        return bytesFingerprint(bytes) == song.record.at("original_sha256").get<std::string>();
    try {
        const auto info = inspectMemory(bytes);
        return info.previousTarget == 0 && info.channels == song.info.channels && std::abs(info.seconds - song.info.seconds) <= 0.05;
    } catch (const std::exception&) {
        // Some maps were published with an Opus song.
        return song.marker && bytes.size() > 4 && std::equal(bytes.begin(), bytes.begin() + 4, "OggS");
    }
}

struct Outcome {
    std::size_t restored = 0, transcoded = 0, kept = 0, lost = 0, covers = 0, dataFiles = 0;
    bool broken = false;  // the map does not load with or without this mod
    std::string problem;
};

class Restorer {
public:
    Restorer(const RestoreOptions& value, const virtualmap::Fetch& download, std::atomic_bool& stop)
        : options(value), fetch(download), cancel(stop), budget(value) {}
    bool offline() const { return failures >= 3; }

    Outcome restore(const fs::path& directory) {
        Outcome outcome;
        removeLeftovers(directory);
        // A damaged map is no reason to need this mod, nor to try for ever.
        const auto damaged = [&](const std::exception& error) {
            if (cancel || isTransient(error)) throw;
            outcome.broken = true;
            outcome.problem = error.what();
        };
        try { outcome.dataFiles = virtualmap::expandData(directory, cancel).files; }
        catch (const std::exception& error) { damaged(error); }  // the song can still be saved
        std::vector<Song> songs;
        try { songs = replacedSongs(directory); }
        catch (const std::exception& error) { damaged(error); }
        if (!songs.empty()) restoreSongs(directory, songs, outcome);
        if (!outcome.lost) virtualmap::removePreviews(directory);
        if (!outcome.lost && !outcome.transcoded && !outcome.kept && !outcome.broken) {
            std::error_code ignored;
            fs::remove(directory / ".qmc-originals.json", ignored);
            fs::remove(directory / ".qmc-results.json", ignored);
        }
        return outcome;
    }

private:
    const RestoreOptions& options;
    const virtualmap::Fetch& fetch;
    std::atomic_bool& cancel;
    SpaceBudget budget;
    std::atomic_uint failures{0};  // network failures in a row

    void show(const fs::path& directory, Work state, double fraction = 0) {
        if (options.board) options.board->update(directory.string(), state, fraction);
    }
    std::map<std::string, std::vector<std::uint8_t>> download(const fs::path& directory, const std::string& hash, const std::vector<std::string>& names,
                                                              const std::vector<Song>& songs) {
        if (offline()) throw RetryableError(WorkFailure::network, "No Internet");
        try {
            try {
                const auto zip = virtualmap::downloadZip(hash, fetch, cancel, true);
                failures = 0;
                show(directory, Work::restoring);
                return filesFromZip(zip, hash, names, cancel);
            } catch (const NotPublished&) {
                std::map<std::string, std::vector<std::uint8_t>> files;
                for (const auto& song : songs)
                    if (auto bytes = virtualmap::songFromNewerVersion(hash, song.record, fetch, cancel); !bytes.empty()) files.emplace(song.name, std::move(bytes));
                failures = 0;
                if (files.empty()) throw;
                return files;
            }
        } catch (const RetryableError& error) {
            if (error.reason == WorkFailure::network) ++failures;
            throw;
        }
    }
    void restoreSongs(const fs::path& directory, const std::vector<Song>& songs, Outcome& outcome) {
        // The version the song came from, even if the map was edited since.
        const auto notes = originalNotes(directory);
        const auto& marker = songs.front().marker;
        const auto hash = marker ? marker->mapHash : notes.is_null() ? mapHash(directory, &cancel) : notes.at("map_hash").get<std::string>();
        const auto cover = virtualmap::coverPath(directory);
        std::vector<std::string> names;
        std::uintmax_t needed = 0;
        for (const auto& song : songs) { names.push_back(song.name); needed += song.originalBytes; }
        if (!cover.empty()) names.push_back(cover.filename().generic_string());
        // Known before downloading: a full headset must not waste the traffic.
        SpaceBudget::Lease lease(budget);
        lease.hold(directory, needed, cancel);
        show(directory, Work::downloading);
        std::map<std::string, std::vector<std::uint8_t>> files;
        try { files = download(directory, hash, names, songs); }
        catch (const NotPublished& error) { outcome.problem = error.what(); }

        if (!files.empty()) {
            needed = 0;
            for (const auto& [name, bytes] : files) needed += bytes.size();
            lease.hold(directory, needed, cancel);
            QMC_CHECKPOINT("map_downloaded");
        }
        // The cover goes first: while the song is not back, an interrupted map
        // is done again from the start.
        if (!cover.empty()) if (const auto found = files.find(cover.filename().generic_string()); found != files.end())
            restoreCover(cover, found->second, outcome);
        for (const auto& song : songs) {
            const auto found = files.find(song.name);
            if (found != files.end() && isOriginal(song, found->second)) {
                const auto stamp = fs::last_write_time(song.path);
                backgroundCheckpoint(cancel);
                replaceFile(song.path, found->second.data(), found->second.size(), cancel, [&] {
                    require(fs::file_size(song.path) == song.bytes && fs::last_write_time(song.path) == stamp, "Song changed while it was being restored");
                });
                forgetOriginalAudio(directory, song.name);
                ++outcome.restored;
                if (isOpus(song.path)) {
                    auto original = song;
                    original.info = inspect(song.path);
                    original.bytes = fs::file_size(song.path);
                    makePlayable(directory, original, lease);
                    ++outcome.transcoded;
                }
                continue;
            }
            if (outcome.problem.empty()) outcome.problem = "This map version is no longer on BeatSaver";
            if (song.marker) ++outcome.lost;
            else if (song.info.codec == "opus") { makePlayable(directory, song, lease); ++outcome.transcoded; }
            else ++outcome.kept;  // already Vorbis
        }
    }
    void restoreCover(const fs::path& cover, const std::vector<std::uint8_t>& original, Outcome& outcome) {
        // Only what this mod makes: a smaller JPEG. A cover changed by the
        // player is not it.
        std::array<unsigned char, 2> head{};
        const auto bytes = fs::file_size(cover);
        { std::ifstream in(cover, std::ios::binary); in.read(reinterpret_cast<char*>(head.data()), 2); }
        if (head[0] != 0xff || head[1] != 0xd8 || bytes >= original.size()) return;
        replaceFile(cover, original.data(), original.size(), cancel);
        ++outcome.covers;
    }
    // The original is gone from BeatSaver. Opus needs this mod; Vorbis does not.
    void makePlayable(const fs::path& directory, const Song& song, SpaceBudget::Lease& lease) {
        const int kbps = song.info.channels == 1 ? 96 : 192;
        lease.hold(directory, static_cast<std::uintmax_t>(song.info.seconds * kbps * 1000 / 8 * 1.25), cancel);
        const auto stamp = fs::last_write_time(song.path);
        Temporary candidate(song.path);
        opusToVorbis(song.path, candidate.path(), kbps, cancel, [&](double fraction) { show(directory, Work::encoding, fraction); });
        Options made;
        made.codec = "vorbis";
        made.bitrateKbps = kbps;
        requireFaithful(inspect(candidate.path(), true, &cancel), song.info, made);
        QMC_CHECKPOINT("map_transcoded");
        candidate.commit(cancel, [&] {
            require(fs::file_size(song.path) == song.bytes && fs::last_write_time(song.path) == stamp, "Song changed while it was being converted");
        });
        QMC_CHECKPOINT("map_written");
    }
};
std::int64_t folderBytes(const fs::path& directory) {
    std::int64_t total = 0;
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(directory, error))
        if (entry.is_regular_file(error)) total += static_cast<std::int64_t>(entry.file_size(error));
    return total;
}
}

RestorePlan planRestore(const std::vector<fs::path>& folders, virtualmap::CrashGuard* guard, std::atomic_bool& cancel, const Progress& progress) {
    RestorePlan plan;
    std::vector<fs::path> batch;
    std::optional<virtualmap::CrashGuard::Watch> watch;
    for (std::size_t i = 0; i < folders.size(); ++i) {
        backgroundCheckpoint(cancel);
        if (i % 25 == 0) {
            watch.reset();
            batch.clear();
            for (auto j = i; j < std::min(folders.size(), i + 25); ++j)
                if (!guard || !guard->suspect(folders[j])) batch.push_back(folders[j]);
            watch.emplace(guard, batch);
        }
        const auto& directory = folders[i];
        if (progress) progress("Checking " + std::to_string(i + 1) + "/" + std::to_string(folders.size()));
        BoardItem item{directory.string(), directory.filename().string()};
        // Looked at when its turn comes, alone.
        bool changed = guard && std::find(batch.begin(), batch.end(), directory) == batch.end();
        if (!changed) {
            item.name = virtualmap::mapTitle(directory);
            try {
                for (const auto& path : virtualmap::compressedFiles(directory)) {
                    changed = true;
                    plan.neededBytes += static_cast<std::int64_t>(codec::plainSize(path)) - static_cast<std::int64_t>(fs::file_size(path));
                }
                for (const auto& song : replacedSongs(directory)) {
                    changed = true;
                    ++plan.songs;
                    plan.downloadBytes += song.originalBytes;
                    plan.neededBytes += static_cast<std::int64_t>(song.originalBytes) - static_cast<std::int64_t>(song.bytes);
                    item.weight += double(song.originalBytes) / (1024 * 1024);
                }
                for (const auto& entry : fs::directory_iterator(directory))
                    changed = changed || entry.path().filename().string().starts_with(".qmc-") || isLeftover(entry.path().filename().string());
            } catch (const std::exception&) {
                if (cancel) throw;
                // A map the game cannot read either is not this mod's to fix,
                // unless part of it is known to be compressed.
            }
        }
        if (changed) plan.items.push_back(std::move(item));
    }
    return plan;
}

Json restoreLibraries(const std::vector<fs::path>& roots, const RestoreOptions& options, const virtualmap::Fetch& fetch,
                      std::atomic_bool& cancel, const Progress& progress) {
    require(bool(fetch), "Missing download transport");
    Json report{{"operation", "restore"}, {"maps", 0}, {"restored_audio", 0}, {"transcoded", 0}, {"kept", 0}, {"lost", 0}, {"covers", 0},
                {"data_files", 0}, {"crash_skipped", 0}, {"errors", 0}, {"needs_mod", 0}, {"additional_bytes", 0LL}, {"rows", Json::array()},
                {"low_disk", false}, {"offline", false}, {"retry_pending", false}, {"cancelled", false}, {"safe_to_uninstall", false}};
    auto& board = options.board;
    struct Shown {
        ProgressBoard* board;
        ~Shown() { if (board) board->end(); }
    } shown{nullptr};
    std::mutex mutex;
    std::size_t total = 0, settled = 0;  // settled: no longer needs the mod
    try {
        auto plan = planRestore(virtualmap::mapFolders(roots, cancel), options.guard, cancel, progress);
        std::vector<fs::path> folders;
        for (const auto& item : plan.items) folders.emplace_back(item.key);
        if (board && !folders.empty()) { board->begin(std::move(plan.items)); shown.board = board; }
        total = folders.size();
        report["maps"] = total;
        const auto suspects = options.guard ? options.guard->suspectsFirst(folders) : 0;
        Restorer restorer(options, fetch, cancel);
        std::atomic_size_t started{0};
        const auto add = [&](const char* key, long long amount) { report[key] = report[key].get<long long>() + amount; };
        const auto work = [&](std::size_t index) {
            const auto& directory = folders[index];
            Json row{{"map", directory.filename().string()}};
            Outcome outcome;
            auto shownAs = Work::done;
            bool dependent = true, retry = false, lowDisk = false;
            std::string detail;
            std::int64_t change = 0;
            if (options.guard && options.guard->blocked(directory)) {
                shownAs = Work::failed;
                detail = "Skipped: the game closed " + std::to_string(virtualmap::CrashGuard::limit) + " times on this map";
                std::lock_guard lock(mutex);
                add("crash_skipped", 1);
            } else {
                const virtualmap::CrashGuard::Watch watch(options.guard, {&directory, 1});
                const auto before = folderBytes(directory);
                if (progress) progress("Restoring " + std::to_string(++started) + "/" + std::to_string(total));
                if (board) board->update(directory.string(), Work::restoring);
                try {
                    backgroundCheckpoint(cancel);
                    outcome = restorer.restore(directory);
                    dependent = outcome.lost > 0;
                    detail = outcome.broken ? "Damaged map: " + outcome.problem : outcome.lost ? "Lost: " + outcome.problem :
                             outcome.transcoded ? "Original not available; converted so it plays without this mod" :
                             outcome.kept ? "Original not available; it already plays without this mod" : "";
                    shownAs = outcome.lost || outcome.broken ? Work::failed : outcome.transcoded || outcome.kept ? Work::kept : Work::done;
                } catch (const std::exception& error) {
                    if (cancel) return false;
                    const auto* transient = dynamic_cast<const RetryableError*>(&error);
                    retry = isTransient(error);
                    lowDisk = transient && transient->reason == WorkFailure::space;
                    detail = error.what();
                    shownAs = Work::failed;
                }
                change = folderBytes(directory) - before;
            }
            std::lock_guard lock(mutex);
            add("restored_audio", static_cast<long long>(outcome.restored));
            add("transcoded", static_cast<long long>(outcome.transcoded));
            add("kept", static_cast<long long>(outcome.kept));
            add("lost", static_cast<long long>(outcome.lost));
            add("covers", static_cast<long long>(outcome.covers));
            add("data_files", static_cast<long long>(outcome.dataFiles));
            add("additional_bytes", change);
            if (retry) report["retry_pending"] = true;
            if (lowDisk) report["low_disk"] = true;
            if (!dependent) ++settled;
            if (shownAs == Work::failed) {
                add("errors", 1);
                if (!report.contains("first_error")) report["first_error"] = detail;
            }
            if (shownAs != Work::done && report["rows"].size() < 4096) {
                row["status"] = shownAs == Work::failed ? "error" : "kept";
                row["detail"] = detail;
                report["rows"].push_back(std::move(row));
            }
            if (board) board->finish(directory.string(), shownAs, -change, detail);
            return !cancel.load();
        };
        bool proceed = true;
        for (std::size_t i = 0; i < suspects && proceed; ++i) proceed = work(i);
        if (proceed) forEachParallel(folders.size() - suspects, options.workers, [&](std::size_t i) { return work(suspects + i); });
        report["offline"] = restorer.offline();
    } catch (const std::exception&) {
        if (!cancel) throw;
        total = std::max<std::size_t>(total, settled + 1);  // unknown: not everything was looked at
    }
    report["cancelled"] = cancel.load();
    report["needs_mod"] = total - settled;
    report["safe_to_uninstall"] = !cancel && total == settled;
    return report;
}
}
