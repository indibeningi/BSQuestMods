#include <thread>
#include "SongLoader/RuntimeSongLoader.hpp"
#include "SongLoader/CustomBeatmapLevel.hpp"
#include "SongLoader/CustomBeatmapLevelsRepository.hpp"
#include "SongLoader/CustomLevelPack.hpp"
#include "CustomJSONData.hpp"
#include "SongCore.hpp"

#include "logging.hpp"
#include "config.hpp"
#include "assets.hpp"

#include "paper2_scotland2/shared/utfcpp/source/utf8.h"
#include "beatsaber-hook/shared/threading.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "bsml/shared/Helpers/utilities.hpp"

#include "Utils/Hashing.hpp"
#include "Utils/File.hpp"
#include "Utils/Cache.hpp"
#include "Utils/DirectoryIndex.hpp"
#include "Utils/MainThreadCall.hpp"

#include "System/Collections/Generic/ICollection_1.hpp"
#include "System/Collections/Generic/IEnumerable_1.hpp"
#include "System/Collections/Generic/IEnumerator_1.hpp"
#include "System/Collections/IEnumerator.hpp"
#include "System/IDisposable.hpp"

#include "Utils/SaveDataVersion.hpp"

DEFINE_TYPE(SongCore::SongLoader, RuntimeSongLoader);

#define MAX_THREAD_COUNT 8

using namespace std::chrono;

namespace SongCore::SongLoader {
    RuntimeSongLoader* RuntimeSongLoader::_instance = nullptr;
    static std::atomic<uint64_t> catalogGeneration{0};

    std::string lowerString(std::string_view str) {
        std::string result;
        result.resize(str.size());
        std::transform(str.begin(), str.end(), result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return result;
    }

    void RuntimeSongLoader::ctor(GlobalNamespace::CustomLevelLoader* customLevelLoader, GlobalNamespace::BeatmapLevelsModel* beatmapLevelsModel, LevelLoader* levelLoader) {
        INVOKE_CTOR();

        _beatmapLevelsModel = beatmapLevelsModel;
        _customLevelLoader = customLevelLoader;
        _levelLoader = levelLoader;

        auto t = time(nullptr);
        auto localTime = *localtime(&t);
        auto evilTime = (localTime.tm_mday == 1 && localTime.tm_mon == 3);
        bool doEvil = evilTime || ((rand() % 20) == 0);

        _customLevelPack = CustomLevelPack::New(fmt::format("{}CustomLevels", CUSTOM_LEVEL_PACK_PREFIX_ID), "Custom Levels", BSML::Utilities::LoadSpriteRaw(doEvil ? IncludedAssets::Resources::CustomLevelsCoverEvil_png : IncludedAssets::Resources::CustomLevelsCover_png));
        _customWIPLevelPack = CustomLevelPack::New(fmt::format("{}CustomWIPLevels", CUSTOM_LEVEL_PACK_PREFIX_ID), "Custom WIP Levels", BSML::Utilities::LoadSpriteRaw(IncludedAssets::Resources::CustomWIPLevelsCover_png));
        _customBeatmapLevelsRepository = CustomBeatmapLevelsRepository::New_ctor();

        _customLevels = SongDict::New_ctor();
        _customWIPLevels = SongDict::New_ctor();
    }

    void RuntimeSongLoader::Initialize() {
        DEBUG("RuntimeSongLoader Initialize");
        if (_instance) { return; }
        _instance = this;

        RefreshSongs(true);
    }

    void RuntimeSongLoader::Dispose() {
        _callbackLifetime->store(true, std::memory_order_release);
        _disposed.store(true, std::memory_order_release);
        if (_instance == this) _instance = nullptr;
        // An active worker owns a GC root until it observes disposal and exits.
        // Clearing its dictionaries here would race with managed writes.
        if (!_refreshQueue.Busy()) {
            _customLevels->Clear();
            _customWIPLevels->Clear();
        }
    }

    void RuntimeSongLoader::PrewarmDiscovery() {
        // Right after starting the headset, checking thousands of map folders takes
        // seconds. Do it while the game boots; the first refresh only revalidates.
        std::thread([custom = config.RootCustomLevelPaths, wip = config.RootCustomWIPLevelPaths] {
            try {
                const auto start = high_resolution_clock::now();
                std::set<LevelPathAndWip> levels;
                CollectLevels(custom, false, levels, false);
                CollectLevels(wip, true, levels, false);
                INFO("Fast early discovery: {} paths in {}ms", levels.size(),
                    duration_cast<milliseconds>(high_resolution_clock::now() - start).count());
            } catch (const std::exception& e) { WARNING("Early discovery failed: {}", e.what()); }
        }).detach();
    }

    void RuntimeSongLoader::CollectLevels(std::filesystem::path const& root, bool isWip, std::set<LevelPathAndWip>& out, bool force, SongDict* loaded) {
        static std::mutex indexMutex;
        static std::unordered_map<std::filesystem::path, Utils::DirectoryIndex> indexes;
        std::lock_guard lock(indexMutex);
        auto [indexIt, inserted] = indexes.try_emplace(root);
        auto& index = indexIt->second;
        uint64_t rootHash = 14695981039346656037ULL;
        for (unsigned char ch : root.string()) { rootHash ^= ch; rootHash *= 1099511628211ULL; }
        auto indexFile = std::filesystem::path(fmt::format("/sdcard/ModData/com.beatgames.beatsaber/Mods/SongCore/FastCache/directories-{:016x}.bin", rootHash));
        if (inserted && index.Load(indexFile, root)) INFO("Restored directory index for {}", root.string());
        for (auto& path : index.Scan(root, force, [](const auto& path, const auto& ec) {
            WARNING("Cannot index {}: {}", path.string(), ec.message());
        }, loaded ? std::function<bool(const std::filesystem::path&)>([loaded](const auto& path) {
            return loaded->ContainsKey(StringW(path.string()));
        }) : nullptr)) out.emplace(path, isWip);
        static Utils::CacheWriter writer([](const auto& file, const auto& bytes) {
            const bool written = Utils::DirectoryIndex::WriteFile(file, bytes);
            if (!written) WARNING("Could not persist directory index {}", file.string());
            return written;
        });
        if (auto changes = index.TakeChanges(root)) writer.Queue(indexFile, std::move(*changes));
        DEBUG("Directory index {}: {} already loaded, {} reused, {} enumerated", root.string(), index.skipped, index.hits - index.skipped, index.misses);
    }

    void RuntimeSongLoader::CollectLevels(std::span<const std::filesystem::path> roots, bool isWip, std::set<LevelPathAndWip>& out, bool force, SongDict* loaded) {
        for (auto& rootPath : roots) {
            if (!std::filesystem::exists(rootPath)) {
                WARNING("Attempted to load songs from folder '{}' but it did not exist! skipping...", rootPath.string());
                continue;
            }

            CollectLevels(rootPath, isWip, out, force, loaded);
        }
    }

    std::shared_future<void> RuntimeSongLoader::RefreshSongs(bool fullRefresh) {
        if (_disposed.load(std::memory_order_acquire)) {
            std::promise<void> done; done.set_value(); return done.get_future().share();
        }
        auto handle = i2c::functions::gchandle_new(this, false);
        auto root = std::shared_ptr<decltype(handle)>(new decltype(handle)(handle), [](auto* value) {
            i2c::functions::gchandle_free(*value); delete value;
        });

        // Preserve the original future/lock fields for mods with the old inline
        // AreSongsRefreshing getter compiled into their binaries.
        std::unique_lock lock(_currentRefreshMutex);
        _currentlyLoadingFuture = _refreshQueue.Request(fullRefresh, [this, root](bool full) {
            if (_disposed.load(std::memory_order_acquire)) return;
            try { RefreshSongs_internal(full); }
            catch (const std::exception& e) { ERROR("Fast refresh failed: {}", e.what()); throw; }
            catch (...) { ERROR("Fast refresh failed with unknown exception"); throw; }
        },
            [](std::function<void()> job) { return il2cpp_async(std::launch::async, std::move(job)); });
        return _currentlyLoadingFuture;
    }

    // Read by Quest Map Compressor, which leaves the storage alone meanwhile.
    static std::atomic_int activeRefreshes{0};

    void RuntimeSongLoader::RefreshSongs_internal(bool fullRefresh) {
        ++activeRefreshes;
        struct Active { ~Active() { --activeRefreshes; } } active;
        // AreRefreshing is already false here, but areLoaded may be true depending on whether this is a new reload or not
        auto refreshStartTime = high_resolution_clock::now();
        InvokeSongsWillRefresh();
        auto discoveryStartTime = high_resolution_clock::now();
        std::set<LevelPathAndWip> levels;
        _areSongsLoaded = false;
        _loadedSongs = 0;

        // Startup restores only native directory listings; every directory stamp
        // is still validated. Explicit full refreshes bypass the persisted index.
        const bool forceDiscovery = fullRefresh && _hasDiscoveredSongs;
        // A full refresh reloads every song, so it also looks at every folder again.
        CollectLevels(config.RootCustomLevelPaths, false, levels, forceDiscovery, fullRefresh ? nullptr : _customLevels);
        CollectLevels(config.RootCustomWIPLevelPaths, true, levels, forceDiscovery, fullRefresh ? nullptr : _customWIPLevels);
        _hasDiscoveredSongs = true;

        INFO("Fast discovery: {} paths in {}ms", levels.size(), duration_cast<milliseconds>(high_resolution_clock::now() - discoveryStartTime).count());

        if (fullRefresh) {
            CustomLevels->Clear();
            CustomWIPLevels->Clear();
        }

        const size_t previousCount = _customLevels->Count + _customWIPLevels->Count;
        // Resolve existing paths once, then queue only work that needs parsing.
        std::vector<LevelPathAndWip> pending;
        pending.reserve(levels.size());
        for (const auto& item : levels) {
            CustomBeatmapLevel* existing = nullptr;
            auto dict = item.isWip ? _customWIPLevels : _customLevels;
            if (!dict->TryGetValue(StringW(item.levelPath.string()), by_ref(existing)) || !existing)
                pending.push_back(item);
        }
        auto loadStartTime = high_resolution_clock::now();
        std::atomic<size_t> next{0};
        const auto hardware = std::thread::hardware_concurrency();
        const auto workerThreadCount = std::min<size_t>(pending.size(), std::min<size_t>(MAX_THREAD_COUNT, hardware ? hardware : 4));
        std::vector<std::future<void>> songLoadFutures;
        songLoadFutures.reserve(workerThreadCount);
        _totalSongs = levels.size();
        _loadedSongs = levels.size() - pending.size();
        INFO("Fast refresh: {} discovered, {} reused, {} pending on {} workers", levels.size(), levels.size() - pending.size(), pending.size(), workerThreadCount);
        for (size_t i = 0; i < workerThreadCount; ++i) {
            songLoadFutures.emplace_back(il2cpp_async(
                &RuntimeSongLoader::RefreshSongWorkerThread, this, &pending, &next, !forceDiscovery));
        }
        for (auto& worker : songLoadFutures) worker.get();
        if (_disposed.load(std::memory_order_acquire)) return;

        size_t actualCount = _customLevels->Count + _customWIPLevels->Count;
        auto time = high_resolution_clock::now() - loadStartTime;
        if (auto ms = duration_cast<milliseconds>(time).count(); ms > 0) {
            INFO("Loaded {} (actual: {}) songs in {}ms", pending.size(), actualCount, ms);
        } else {
            auto µs = (float)duration_cast<nanoseconds>(time).count() / 1000.0f;
            INFO("Loaded {} (actual: {}) songs in {}us", levels.size(), actualCount, µs);
        }

        auto publish = [&] {
            if (_disposed.load(std::memory_order_acquire)) return;
        if (fullRefresh || actualCount != previousCount || actualCount != _allLoadedLevels.size()) {
        // anonymous function to get the values from a songdict into a vector
        static auto GetValues = [](SongDict* dict){
            std::vector<CustomBeatmapLevel*> vec;
            vec.reserve(dict->Count);

            auto enumerator = dict->GetEnumerator();
            while(enumerator->i___System__Collections__IEnumerator()->MoveNext()) {
                vec.emplace_back(enumerator->Current.Value);
            }
            enumerator->i___System__IDisposable()->Dispose();

            return vec;
        };

        auto collectionUpdateStartTime = high_resolution_clock::now();

        auto customLevelValues = GetValues(_customLevels);
        auto customWIPLevelValues = GetValues(_customWIPLevels);

        _customLevelPack->SetLevels(customLevelValues);
        _customLevelPack->SortLevels();

        _customWIPLevelPack->SetLevels(customWIPLevelValues);
        _customWIPLevelPack->SortLevels();

        {
            std::vector<CustomBeatmapLevel*> allLevels;
            allLevels.reserve(actualCount);

            // insert wip levels before other loaded levels
            allLevels.insert(allLevels.begin(), customWIPLevelValues.begin(), customWIPLevelValues.end());
            allLevels.insert(allLevels.begin(), customLevelValues.begin(), customLevelValues.end());

            std::unordered_map<std::string, CustomBeatmapLevel*> levelIdsToLevels;
            std::unordered_map<std::string, CustomBeatmapLevel*> hashesToLevels;
            levelIdsToLevels.reserve(actualCount);
            hashesToLevels.reserve(actualCount);

            for (auto const level : allLevels) {
                std::string levelID = lowerString(static_cast<std::string>(level->levelID));

                levelIdsToLevels[levelID] = level;
                hashesToLevels[std::string(GetHashFromLevelID(levelID))] = level;
            }

            // touch collections as short as possible by using move
            _allLoadedLevels = std::move(allLevels);
            _levelIdsToLevels = std::move(levelIdsToLevels);
            _hashesToLevels = std::move(hashesToLevels);
            catalogGeneration.fetch_add(1, std::memory_order_release);
        }

        INFO("Updated collections after load in {}ms", duration_cast<milliseconds>(high_resolution_clock::now() - collectionUpdateStartTime).count());

        } else {
            INFO("Fast refresh: song collections unchanged; keeping existing arrays and indexes");
        }

        };
        Utils::MainThreadCall(_callbackLifetime,
            [] { return BSML::MainThreadScheduler::CurrentThreadIsMainThread(); },
            [](auto job) { BSML::MainThreadScheduler::Schedule(std::move(job)); }, publish);
        if (_disposed.load(std::memory_order_acquire)) return;

        // events happen on main thread anyway so we don't have to queue up on main thread
        auto packStartTime = high_resolution_clock::now();
        RefreshLevelPacks();
        INFO("Fast pack callbacks: {}ms", duration_cast<milliseconds>(high_resolution_clock::now() - packStartTime).count());

        // same goes here, it's already on main thread
        auto loadedEventStartTime = high_resolution_clock::now();
        InvokeSongsLoaded(_allLoadedLevels);
        INFO("Fast loaded callbacks: {}ms", duration_cast<milliseconds>(high_resolution_clock::now() - loadedEventStartTime).count());
        _areSongsLoaded = true;

        // The songs are ready: whoever waits for this refresh must not wait for the disk.
        const auto saveCache = [] {
            auto cacheStartTime = high_resolution_clock::now();
            try { Utils::SaveSongInfoCache(); }
            catch (const std::exception& e) { WARNING("Could not save song cache: {}", e.what()); return; }
            INFO("Fast cache save/check: {}ms", duration_cast<milliseconds>(high_resolution_clock::now() - cacheStartTime).count());
        };
        try { std::thread(saveCache).detach(); } catch (const std::system_error&) { saveCache(); }
        INFO("Refresh performed in {}ms", duration_cast<milliseconds>(high_resolution_clock::now() - refreshStartTime).count());
    }

    void RuntimeSongLoader::RefreshSongWorkerThread(const std::vector<LevelPathAndWip>* pending, std::atomic<size_t>* next, bool light) {
        while (!_disposed.load(std::memory_order_acquire)) {
            const auto index = next->fetch_add(1, std::memory_order_relaxed);
            if (index >= pending->size()) break;
            const auto& [levelPath, isWip] = (*pending)[index];

            // we got an invalid levelPath
            if (levelPath.empty()) {
                _loadedSongs++;
                continue;
            }

            try {
                auto startTime = high_resolution_clock::now();
                Utils::SongCacheReadScope cacheRead(levelPath, light);
                CustomBeatmapLevel* level = nullptr;
                StringW csLevelPath(levelPath.string());

                // pick the dictionary we need to add / check from based on whether this song is WIP
                auto targetDict = isWip ? _customWIPLevels : _customLevels;

                // preliminary check to see whether the song we are looking for already is in our dictionary
                bool containsKey = targetDict->ContainsKey(csLevelPath);
                if (containsKey) {
                    level = targetDict->get_Item(csLevelPath);
                }

                // if the level is not yet set, attempt loading levelinfosavedata from the song path, then load custom preview beatmap level from that
                if (!level) {
                    static Version v4(4);
                    Utils::InfoTextScope infoRead(levelPath);
                    auto v = VersionFromFileData(infoRead.document.bytes);
                    if (v < v4) { // v3
                        auto saveData = _levelLoader->GetSaveDataFromV3(levelPath);
                        if (saveData) {
                            std::string hash;
                            level = _levelLoader->LoadCustomBeatmapLevel(levelPath, isWip, saveData, hash);
                        }
                    } else { // v4
                        auto saveData = _levelLoader->GetSaveDataFromV4(levelPath);
                        if (saveData) {
                            std::string hash;
                            level = _levelLoader->LoadCustomBeatmapLevel(levelPath, isWip, saveData, hash);
                        }
                    }
                }

                // if we now have a level, add it to the target dictionary, else log a failure
                if (level) {
                    targetDict->TryAdd(csLevelPath, level);
                } else {
                    WARNING("Somehow failed to load song at path {}", levelPath.string());
                }

                const auto elapsed = duration_cast<milliseconds>(high_resolution_clock::now() - startTime).count();
                if (elapsed >= 250) DEBUG("Slow metadata load at {}: {}ms", levelPath.string(), elapsed);

                // update progress
                _loadedSongs++;
            } catch (std::exception const& e) {
                ERROR("Caught exception of type {} while loading song @ path '{}', song will be skipped! what: {}", typeid(e).name(), levelPath.string(), e.what());
                // if an error was caught, a song failed to load so we decrease total song count
                _totalSongs--;
            } catch (...) {
                ERROR("Caught exception of unknown type (current_exception typeid: {}) while loading song @ path '{}', song will be skipped!", typeid(std::current_exception()).name(), levelPath.string());
                // if an error was caught, a song failed to load so we decrease total song count
                _totalSongs--;
            }
        }
    }

    void RuntimeSongLoader::RefreshLevelPacks() {
        if (_disposed.load(std::memory_order_acquire)) return;
        // Publish repository changes on Unity's main thread, together with the
        // playlist callbacks, rather than modifying dictionaries from a worker.
        if (!BSML::MainThreadScheduler::CurrentThreadIsMainThread()) {
            Utils::MainThreadCall(_callbackLifetime,
                [] { return BSML::MainThreadScheduler::CurrentThreadIsMainThread(); },
                [](auto job) { BSML::MainThreadScheduler::Schedule(std::move(job)); },
                [this] { RefreshLevelPacks(); });
            return;
        }
        // A standalone pack reload can follow DLC/third-party catalog changes.
        // Invalidate consumers' pointer/missing-song caches conservatively.
        if (!_refreshQueue.Busy()) catalogGeneration.fetch_add(1, std::memory_order_release);
        auto allLoaded = i2c::cast<SongLoader::CustomBeatmapLevelsRepository*>(_beatmapLevelsModel->_allLoadedBeatmapLevelsRepository);
        for (auto pack : _customBeatmapLevelsRepository->CopyLevelPacks()) {
            allLoaded->RemoveLevelPack(pack);
        }
        _customBeatmapLevelsRepository->ClearLevelPacks();

        _customBeatmapLevelsRepository->AddLevelPack(_customLevelPack);
        _customBeatmapLevelsRepository->AddLevelPack(_customWIPLevelPack);

        InvokeCustomLevelPacksWillRefresh(_customBeatmapLevelsRepository);

        _customBeatmapLevelsRepository->FixBackingDictionaries();

        for (auto pack : _customBeatmapLevelsRepository->CopyLevelPacks()) {
            allLoaded->AddLevelPack(pack);
        }

        allLoaded->FixBackingDictionaries();

        InvokeCustomLevelPacksRefreshed(_customBeatmapLevelsRepository);
    }

    void RuntimeSongLoader::DeleteSong_internal(std::filesystem::path levelPath) {
        INFO("Deleting song @ path {}", levelPath.string());
        auto csPath = StringW(levelPath.string());
        SongDict* targetDict = nullptr;

        CustomBeatmapLevel* level = nullptr;

        if (CustomLevels->ContainsKey(csPath)) {
            targetDict = CustomLevels;
            level = CustomLevels->get_Item(csPath);
        } else if (CustomWIPLevels->ContainsKey(csPath)) {
            targetDict = CustomWIPLevels;
            level = CustomWIPLevels->get_Item(csPath);
        }

        if (!targetDict) {
            WARNING("Level with path {} was attempted to be deleted, but it couldn't be found in the songloader dictionaries! returning...", levelPath.string());
            return;
        } else if (!level) {
            WARNING("Somehow the stored beatmap level was null, just removing from the dictionary and nothing else...");
            targetDict->System_Collections_Generic_IDictionary_TKey_TValue__Remove(csPath);
            return;
        }

        // let consumers of our api know a song will be deleted
        InvokeSongWillBeDeleted(level);

        std::error_code error_code;
        std::filesystem::remove_all(levelPath, error_code);

        if (error_code) WARNING("Error occurred during removal of {}: {}", levelPath.string(), error_code.message());
        if (!targetDict->System_Collections_Generic_IDictionary_TKey_TValue__Remove(csPath)) WARNING("Failed to remove beatmap for {} from dictionary!", levelPath.string());

        // since a (soft) refresh is required after a reload, there's no need to remove from the c++ collections
        // like _allLoadedLevels, _levelIdsToLevels, _hashesToLevels

        Utils::RemoveCachedInfo(levelPath);
        // let consumers of our api know a song was deleted
        InvokeSongDeleted();
    }

    std::future<void> RuntimeSongLoader::DeleteSong(std::filesystem::path const& levelPath) {
        return il2cpp_async(&RuntimeSongLoader::DeleteSong_internal, this, levelPath);
    }

    std::future<void> RuntimeSongLoader::DeleteSong(CustomBeatmapLevel* beatmapLevel) {
        if (!beatmapLevel) return std::future<void>();
        return DeleteSong(static_cast<std::string>(beatmapLevel->customLevelPath));
    }

    CustomBeatmapLevel* RuntimeSongLoader::GetLevelByPath(std::filesystem::path const& levelPath) {
        auto csPath = StringW(levelPath.string());

        CustomBeatmapLevel* level = nullptr;
        if (CustomLevels->TryGetValue(csPath, by_ref(level))) return level;
        else if (CustomWIPLevels->TryGetValue(csPath, by_ref(level))) return level;

        return GetLevelByFunction([path = levelPath.string()](auto level){ return level->customLevelPath == path; });
    }

    CustomBeatmapLevel* RuntimeSongLoader::GetLevelByLevelID(std::string_view levelID) {
        // check levelids map first, if not found iterate all levels
        std::string idString(lowerString(levelID));
        auto itr = _levelIdsToLevels.find(idString);
        if (itr != _levelIdsToLevels.end()) return itr->second;
        return nullptr;
    }

    CustomBeatmapLevel* RuntimeSongLoader::GetLevelByHash(std::string_view hash_view) {
        std::string hashString = lowerString(hash_view);
        auto itr = _hashesToLevels.find(hashString);
        if (itr != _hashesToLevels.end()) return itr->second;
        return nullptr;
    }

    CustomBeatmapLevel* RuntimeSongLoader::GetLevelByFunction(std::function<bool(CustomBeatmapLevel*)> searchFunction) {
        auto levelItr = std::find_if(AllLevels.begin(), AllLevels.end(), searchFunction);
        if (levelItr == AllLevels.end()) return nullptr;
        return *levelItr;
    }

    std::filesystem::path RuntimeSongLoader::get_SongPath() const {
        return SongCore::API::Loading::GetPreferredCustomLevelPath();
    }

    std::filesystem::path RuntimeSongLoader::get_WIPSongPath() const {
        return SongCore::API::Loading::GetPreferredCustomWIPLevelPath();
    }

    std::string_view RuntimeSongLoader::GetHashFromLevelID(std::string_view levelid) {
        if (!levelid.starts_with("custom_level_")) return levelid;
        levelid = levelid.substr(13);
        return levelid.substr(0, levelid.find(' '));
    }

    std::u16string_view RuntimeSongLoader::GetHashFromLevelID(std::u16string_view levelid) {
        if (!levelid.starts_with(u"custom_level_")) return levelid;
        levelid = levelid.substr(13);
        return levelid.substr(0, levelid.find(u' '));
    }

// macro to wrap an event invoke into something that always executes on main thread. could we just check whether we are on main thread and invoke in place? sure, but where's the fun in that!
#define EVENT_MAIN_THREAD_INVOKE_WRAPPER(event, ...) do { \
    Utils::MainThreadCall(_callbackLifetime, \
        [] { return BSML::MainThreadScheduler::CurrentThreadIsMainThread(); }, \
        [](auto job) { BSML::MainThreadScheduler::Schedule(std::move(job)); }, \
        [this __VA_OPT__(, __VA_ARGS__)] { \
            event.invoke(__VA_ARGS__); \
            SongCore::API::Loading::Get##event##Event().invoke(__VA_ARGS__); \
        }); \
} while (0)

    void RuntimeSongLoader::InvokeSongsWillRefresh() const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(SongsWillRefresh);
    }

    void RuntimeSongLoader::InvokeSongsLoaded(std::span<CustomBeatmapLevel* const> levels) const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(SongsLoaded, levels);
    }

    void RuntimeSongLoader::InvokeCustomLevelPacksWillRefresh(SongCore::SongLoader::CustomBeatmapLevelsRepository* customLevelsRepository) const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(CustomLevelPacksWillRefresh, customLevelsRepository);
    }

    void RuntimeSongLoader::InvokeCustomLevelPacksRefreshed(SongCore::SongLoader::CustomBeatmapLevelsRepository* customLevelsRepository) const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(CustomLevelPacksRefreshed, customLevelsRepository);
    }

    void RuntimeSongLoader::InvokeSongWillBeDeleted(CustomBeatmapLevel* level) const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(SongWillBeDeleted, level);
    }

    void RuntimeSongLoader::InvokeSongDeleted() const {
        EVENT_MAIN_THREAD_INVOKE_WRAPPER(SongDeleted);
    }
}

extern "C" __attribute__((visibility("default"))) bool SongCoreFast_IsRefreshing() noexcept {
    return SongCore::SongLoader::activeRefreshes.load(std::memory_order_relaxed) > 0;
}

extern "C" __attribute__((visibility("default"))) uint64_t SongCoreFast_GetCatalogGeneration() noexcept {
    return SongCore::SongLoader::catalogGeneration.load(std::memory_order_acquire);
}
