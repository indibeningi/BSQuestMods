#include "quest_virtual.hpp"
#include "map_codec.hpp"
#include "restore.hpp"
#include "virtual_library.hpp"
#if QMC_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
#include "beatsaber-hook/shared/hooking.hpp"
namespace il2cpp_functions = i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "beatsaber-hook/shared/utils/hooking.hpp"
#endif
#include "paper2_scotland2/shared/logger.hpp"
#include "GlobalNamespace/BeatmapLevelDataUtils.hpp"
#include "GlobalNamespace/FileSystemPreviewMediaData.hpp"
#include "GlobalNamespace/SongPreviewPlayer.hpp"
#include "System/Action.hpp"
#include "UnityEngine/AudioClip.hpp"
#include "System/Threading/CancellationToken.hpp"
#include "System/Threading/Tasks/Task.hpp"
#include "System/Threading/Tasks/Task_1.hpp"
#include <dlfcn.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

// SongCore hashes and measures maps from native code, past the game's reader.
extern "C" __attribute__((visibility("default"))) int QMC_ReadMapFile(
    const char* path, void (*sink)(void*, const char*, std::size_t), void* context) {
    if (!path || !sink) return 0;
    try {
        const auto text = qmc::codec::readMapFile(path);
        sink(context, text.data(), text.size());
        return 1;
    } catch (...) { return 0; }
}

namespace {
constexpr auto logger = Paper::ConstLoggerContext("QuestMapCompressor_Streaming");
// Compressed songs average about 4 MB, so this keeps a few dozen around.
constexpr std::size_t songCacheBytes = 128ULL * 1024 * 1024;
std::atomic_uint64_t downloads{0}, downloadFailures{0}, mapReads{0};

qmc::SongCache& songCache() {
    static auto* cache = new qmc::SongCache(songCacheBytes);
    return *cache;
}
std::mutex cancelMutex;
std::shared_ptr<std::atomic_bool> downloadCancel = std::make_shared<std::atomic_bool>(false);
std::shared_ptr<std::atomic_bool> currentCancel() {
    std::lock_guard lock(cancelMutex);
    return downloadCancel;
}

struct Request {
    std::string hash;
    qmc::fs::path map;
    bool preview;
    std::function<bool()> cancelled;
    std::function<void(qmc::SongCache::Bytes, std::string)> done;
};

qmc::SongCache::Bytes load(const std::string& hash, const std::function<bool()>& cancelled) {
    return songCache().get(hash, [&] {
        const auto cancel = currentCancel();
        const auto download = qmc::quest::memoryDownload(false);
        using Clock = std::chrono::steady_clock;
        const auto started = Clock::now();
        Clock::duration network{};
        std::size_t transferred = 0;
        const qmc::virtualmap::Fetch fetch = [&](const std::string& url, std::size_t maximum, std::atomic_bool& stop) {
            const auto before = Clock::now();
            auto bytes = download(url, maximum, stop);
            network += Clock::now() - before;
            transferred += bytes.size();
            return bytes;
        };
        const auto milliseconds = [](Clock::duration value) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(value).count();
        };
        for (int attempt = 1;; ++attempt) {
            try {
                if (cancelled()) throw std::runtime_error("Song load cancelled");
                auto song = qmc::virtualmap::downloadSong(hash, fetch, *cancel);
                ++downloads;
                logger.info("Downloaded song {} ({} KiB) in {} ms; network {} ms for {} KiB", hash, song.size() / 1024,
                            milliseconds(Clock::now() - started), milliseconds(network), transferred / 1024);
                return song;
            } catch (const std::exception& error) {
                if (attempt >= 3 || cancelled() || *cancel) {
                    ++downloadFailures;
                    throw;
                }
                logger.warn("Song download {} failed, retrying: {}", hash, error.what());
                std::this_thread::sleep_for(std::chrono::seconds(attempt));
            }
        }
    });
}

// A virtual map converted before previews existed gets its excerpt here.
void keepPreview(const qmc::fs::path& map, const std::string& hash, const qmc::SongCache::Bytes& song) {
    static std::mutex mutex;
    std::lock_guard lock(mutex);
    std::error_code error;
    if (map.empty() || qmc::fs::exists(map / qmc::virtualmap::previewName(hash), error)) return;
    try {
        const auto cancel = currentCancel();
        qmc::virtualmap::writePreview(map, hash, song, *cancel);
        logger.info("Created the preview of {}", hash);
    } catch (const std::exception& failure) {
        logger.warn("Cannot create the preview of {}: {}", hash, failure.what());
    }
}

// Downloads a song the player is still looking at, so that pressing play finds it
// ready. Scrolling past a map costs nothing, and only one runs at a time.
class Prefetch {
    std::mutex mutex;
    std::condition_variable changed;
    std::string wanted;
    std::chrono::steady_clock::time_point due;

    void run() {
        if (!il2cpp_functions::thread_current()) il2cpp_functions::thread_attach(il2cpp_functions::domain_get());
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock, [&] { return !wanted.empty(); });
            const auto hash = wanted;
            const auto when = due;
            if (changed.wait_until(lock, when, [&] { return wanted != hash || due != when; })) continue;
            wanted.clear();
            lock.unlock();
            if (!songCache().peek(hash)) {
                try { load(hash, [] { return false; }); }
                catch (const std::exception& error) { logger.warn("Cannot prefetch song {}: {}", hash, error.what()); }
                catch (...) { logger.warn("Cannot prefetch song {}", hash); }
            }
            lock.lock();
        }
    }

public:
    static constexpr std::chrono::seconds dwell{3};
    Prefetch() { std::thread([this] { run(); }).detach(); }
    // An empty hash means the player moved on to something with nothing to fetch.
    void want(std::string hash) {
        {
            std::lock_guard lock(mutex);
            if (hash == wanted) return;
            wanted = std::move(hash);
            due = std::chrono::steady_clock::now() + dwell;
        }
        changed.notify_all();
    }
};

class Downloads {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Request> requests;

    void run(bool gameplayOnly) {
        if (!il2cpp_functions::thread_current()) il2cpp_functions::thread_attach(il2cpp_functions::domain_get());
        for (;;) {
            std::optional<Request> request;
            {
                std::unique_lock lock(mutex);
                changed.wait(lock, [&] { return !requests.empty() && (!gameplayOnly || !requests.front().preview); });
                request = std::move(requests.front());
                requests.pop_front();
            }
            qmc::SongCache::Bytes song;
            std::string error;
            try {
                song = load(request->hash, request->cancelled);
            } catch (const std::exception& e) {
                error = e.what();
            } catch (...) {
                error = "Unexpected song download failure";
            }
            if (!error.empty()) logger.error("Cannot load song {}: {}", request->hash, error);
            try { request->done(song, std::move(error)); }
            catch (...) { logger.error("Cannot deliver song {}", request->hash); }
            // After delivery: playback never waits for this.
            if (song) keepPreview(request->map, request->hash, song);
        }
    }

public:
    Downloads() {
        // Two for anything, one kept free so a level start never waits on previews.
        for (const bool gameplayOnly : {false, false, true}) std::thread([this, gameplayOnly] { run(gameplayOnly); }).detach();
    }
    void push(Request request) {
        {
            std::lock_guard lock(mutex);
            const auto firstPreview = std::find_if(requests.begin(), requests.end(), [](const Request& r) { return r.preview; });
            requests.insert(firstPreview, std::move(request));
        }
        changed.notify_all();
    }
};

std::optional<std::string> compressedText(StringW path) {
    if (!path) return std::nullopt;
    std::string name = static_cast<std::string>(path);
    if (name.starts_with("file://")) name.erase(0, 7);
    if (!qmc::codec::isCompressedFile(name)) return std::nullopt;
    try {
        auto text = qmc::codec::readMapFile(name);
        ++mapReads;
        return text;
    } catch (const std::exception& error) {
        logger.error("Cannot decompress {}: {}", name, error.what());
        return std::nullopt;
    }
}
StringW managed(const std::string& text) {
    const std::size_t skip = text.starts_with("\xef\xbb\xbf") ? 3 : 0;
    return StringW(il2cpp_functions::string_new_len(text.data() + skip, static_cast<std::uint32_t>(text.size() - skip)));
}

std::mutex excerptMutex;
std::unordered_map<void*, std::string> excerpts; // what each preview object last loaded
std::atomic_bool excerptsPlayable{false};

// An excerpt is the whole preview, so it plays from its start and not from the
// preview time of the song.
MAKE_HOOK_MATCH(QmcPreviewCrossfade,
                static_cast<void (GlobalNamespace::SongPreviewPlayer::*)(UnityEngine::AudioClip*, float, float, float, bool, System::Action*)>(
                    &GlobalNamespace::SongPreviewPlayer::CrossfadeTo),
                void, GlobalNamespace::SongPreviewPlayer* self, UnityEngine::AudioClip* clip, float musicVolume, float startTime,
                float duration, bool isDefault, System::Action* onFadeOut) {
    if (clip && !isDefault) {
        static auto* prefetch = new Prefetch();
        const std::string name = static_cast<std::string>(clip->get_name());
        const auto prefix = qmc::virtualmap::previewPrefix;
        if (name.starts_with(prefix) && name.size() >= prefix.size() + 40) {
            startTime = 0;
            duration = clip->get_length();
            prefetch->want(name.substr(prefix.size(), 40));
        } else {
            prefetch->want({});
        }
    }
    QmcPreviewCrossfade(self, clip, musicVolume, startTime, duration, isDefault, onFadeOut);
}
MAKE_HOOK_MATCH(QmcUnloadPreview, &GlobalNamespace::FileSystemPreviewMediaData::UnloadPreviewAudioClip, void,
                GlobalNamespace::FileSystemPreviewMediaData* self) {
    const qmc::quest::PreviewPath excerpt(self, false);
    QmcUnloadPreview(self);
}

// Every map data read of the game goes through these two.
MAKE_HOOK_MATCH(QmcReadMapText, &GlobalNamespace::BeatmapLevelDataUtils::ReadAllTextFromPath, StringW, StringW path) {
    if (const auto text = compressedText(path)) return managed(*text);
    return QmcReadMapText(path);
}
MAKE_HOOK_MATCH(QmcReadMapTextAsync, &GlobalNamespace::BeatmapLevelDataUtils::ReadAllTextFromPathAsync,
                System::Threading::Tasks::Task_1<StringW>*, StringW path, System::Threading::CancellationToken token) {
    if (const auto text = compressedText(path)) return System::Threading::Tasks::Task::FromResult<StringW>(managed(*text));
    return QmcReadMapTextAsync(path, token);
}
}

namespace qmc::quest {
PreviewPath::PreviewPath(GlobalNamespace::FileSystemPreviewMediaData* preview, bool loading) {
    if (!preview || !excerptsPlayable) return;
    const StringW current = preview->__cordl_internal_get__previewAudioClipPath();
    std::string excerpt;
    {
        std::lock_guard lock(excerptMutex);
        if (loading) {
            excerpts.erase(preview);
            if (current) {
                std::string path = static_cast<std::string>(current);
                if (path.starts_with("file://")) path.erase(0, 7);
                const fs::path file(path);
                if (const auto song = virtualmap::readMarker(file)) {
                    const auto candidate = file.parent_path() / virtualmap::previewName(song->mapHash);
                    std::error_code error;
                    if (fs::is_regular_file(candidate, error)) excerpts[preview] = candidate.string();
                }
            }
        }
        if (const auto found = excerpts.find(preview); found != excerpts.end()) excerpt = found->second;
    }
    if (excerpt.empty()) return;
    data = preview;
    original = current.convert();
    data->__cordl_internal_set__previewAudioClipPath(StringW(excerpt));
}

PreviewPath::~PreviewPath() {
    if (data) data->__cordl_internal_set__previewAudioClipPath(StringW(original));
}

bool installVirtualMaps() {
    INSTALL_HOOK(logger, QmcPreviewCrossfade);
    INSTALL_HOOK(logger, QmcUnloadPreview);
#if QMC_GAME_GENERATION >= 4503
    excerptsPlayable = hook_QmcPreviewCrossfade::QmcPreviewCrossfade && hook_QmcUnloadPreview::QmcUnloadPreview;
#else
    excerptsPlayable = Hook_QmcPreviewCrossfade::QmcPreviewCrossfade && Hook_QmcUnloadPreview::QmcUnloadPreview;
#endif
    INSTALL_HOOK(logger, QmcReadMapText);
    INSTALL_HOOK(logger, QmcReadMapTextAsync);
#if QMC_GAME_GENERATION >= 4503
    const bool hooked = hook_QmcReadMapText::QmcReadMapText && hook_QmcReadMapTextAsync::QmcReadMapTextAsync;
#else
    const bool hooked = Hook_QmcReadMapText::QmcReadMapText && Hook_QmcReadMapTextAsync::QmcReadMapTextAsync;
#endif
    void* songcore = dlopen("libsongcore.so", RTLD_NOW | RTLD_NOLOAD);
    if (!songcore) return false;
    const bool bridged = dlsym(songcore, "SongCoreFast_ReadsCompressedMaps") != nullptr;
    // While SongCore looks for new songs the game waits with its progress bar at
    // zero, for example for a map downloaded in a multiplayer lobby. Reading and
    // writing maps at the same time made that several times slower.
    const auto refreshing = reinterpret_cast<bool (*)() noexcept>(dlsym(songcore, "SongCoreFast_IsRefreshing"));
    // The library stays loaded: the workers keep calling into it.
    if (refreshing) setBackgroundYield(refreshing);
    else dlclose(songcore);
    logger.info("Compressed map reader {}; SongCore support {}", hooked ? "installed" : "unavailable", bridged ? "present" : "missing");
    return hooked && bridged;
}

void requestSong(const std::string& hash, const fs::path& map, bool preview, std::function<bool()> cancelled,
                 std::function<void(SongCache::Bytes, std::string)> done) {
    if (auto cached = songCache().peek(hash)) {
        done(std::move(cached), {});
        return;
    }
    static auto* queue = new Downloads();
    queue->push({hash, map, preview, std::move(cancelled), std::move(done)});
}

void cancelSongDownloads() {
    std::lock_guard lock(cancelMutex);
    *downloadCancel = true;
    downloadCancel = std::make_shared<std::atomic_bool>(false);
}

nlohmann::json songDiagnostics() {
    return {{"songs_cached", songCache().songs()}, {"song_cache_bytes", songCache().bytes()},
            {"song_downloads", downloads.load()}, {"song_download_failures", downloadFailures.load()},
            {"compressed_map_reads", mapReads.load()}};
}
}
