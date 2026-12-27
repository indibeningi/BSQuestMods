#include "PlaylistCore.hpp"
#include "IncrementalRefresh.hpp"
#include "SafeFile.hpp"
#include "ImageHeader.hpp"
#include "CoverDecoder.hpp"
#include "System/IntPtr.hpp"
#include <mutex>
#include <sys/resource.h>
#include "LegacyMigration.hpp"
#include <chrono>
#include <atomic>
#include <cctype>
#include <deque>
#include <thread>
#include "UnityEngine/Object.hpp"
#include <dlfcn.h>
#include <utility>

#include "GlobalNamespace/BeatmapLevel.hpp"
#include "GlobalNamespace/CustomLevelLoader.hpp"
#include "Main.hpp"
#include "ResettableStaticPtr.hpp"
#include "Settings.hpp"
#include "SpriteCache.hpp"
#include "System/Convert.hpp"
#include "System/IO/File.hpp"
#include "Types/BPList.hpp"
#include "Types/Config.hpp"
#include "UnityEngine/ImageConversion.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/SpriteMeshType.hpp"
#include "UnityEngine/Texture2D.hpp"
#include "UnityEngine/TextureFormat.hpp"
#include "Utils.hpp"
#include "assets.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-utils.hpp"
#include "beatsaverplusplus/shared/BeatSaver.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "metacore/shared/songs.hpp"
#include "metacore/shared/strings.hpp"
#include "metacore/shared/unity.hpp"
#include "songcore/shared/SongCore.hpp"

using namespace SongCore;
using namespace SongCore::SongLoader;
using namespace PlaylistCore::Utils;
using namespace GlobalNamespace;

namespace PlaylistCore {

    std::map<std::string, Playlist*> path_playlists;
    std::unordered_map<UnityEngine::Sprite*, std::string> image_paths;

    // array of all loaded images
    std::vector<UnityEngine::Sprite*> loadedImages;

    bool hasLoaded = false;
    // all unusable playlists
    std::unordered_set<std::string> staticPackIDs{};
    // playlists that need to be reloaded on the next reload
    std::unordered_set<Playlist*> needsReloadPlaylists{};
    // functions that filter out playlists from being shown
    std::vector<std::pair<modloader::ModInfo, std::function<bool(std::string const& path)>>> playlistFilters;

    static Incremental::RefreshIndex refreshIndex, coverIndex;
    static bool forceNextRefresh = false;
    static Incremental::LookupMemo<BeatmapLevel*> lookupMemo;
    static uint64_t CatalogGeneration() {
        using Getter = uint64_t(*)();
        static auto getter = []() -> Getter {
            void* core = dlopen("libsongcore.so", RTLD_NOW | RTLD_NOLOAD);
            if (!core) return nullptr;
            auto result = reinterpret_cast<Getter>(dlsym(core, "SongCoreFast_GetCatalogGeneration"));
            dlclose(core); return result;
        }();
        static uint64_t fallback = 0;
        return getter ? getter() : ++fallback;
    }
    // SongCore keeps custom levels in a map; MetaCore resolves the rest through
    // the game, which costs far more per song.
    static BeatmapLevel* FindLevel(const std::string& id) {
        if (id.starts_with("custom_level_")) {
            // Packs are refreshed before SongCore reports the songs as loaded, so
            // only a missing level may still need the slow path during that time.
            if (auto level = API::Loading::GetLevelByLevelID(id)) return level;
            if (API::Loading::AreSongsLoaded()) return nullptr;
        }
        return MetaCore::Songs::FindLevel(id);
    }
    static std::string LowerId(std::string id) {
        for (char& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return id;
    }
    static std::unordered_set<std::string> ResolvedIds(Playlist* playlist) {
        std::unordered_set<std::string> ids;
        auto& pack = playlist->playlistCS;
        if (!pack || !pack->_beatmapLevels) return ids;
        for (auto level : ArrayW<BeatmapLevel*>(pack->_beatmapLevels))
            if (level) ids.insert(LowerId(static_cast<std::string>(level->levelID)));
        return ids;
    }
    static bool BindSongs(Playlist* playlist) {
        auto resolved = Incremental::Resolve(playlist->playlistJSON.Songs,
            [](const std::string& id) { return lookupMemo.Get(id, [](const std::string& key) { return FindLevel(key); }); },
            [](auto level) { return std::string(level->levelID); },
            [](const std::string& id) { return MetaCore::Songs::GetHash(id); });
        auto& pack = playlist->playlistCS;
        auto previous = pack->_beatmapLevels;
        bool same = previous && previous.size() == resolved.levels.size();
        if (same) for (size_t i = 0; i < resolved.levels.size(); ++i) if (previous[i] != resolved.levels[i]) { same = false; break; }
        if (!same) pack->SetLevels(resolved.levels);
        return resolved.changed;
    }

    void Playlist::Save() {
        if (!Files::WriteAtomic(path, WriteToString(playlistJSON)))
            LOG_ERROR("Error saving playlist! Path: {}", path);
    }

    UnityEngine::Sprite* GetDefaultCoverImage() {
        if (auto ret = HasCachedSprite("default"))
            return ret;
        auto ret = BSML::Lite::ArrayToSprite(IncludedAssets::LevelPack_png);
        CacheSprite(ret, "default");
        return ret;
    }

    // The playlist's embedded image without "data:image/png;base64,"-like metadata.
    static std::optional<std::string_view> CoverData(const BPList& list) {
        if (!list.ImageString.has_value()) return std::nullopt;
        std::string_view data = list.ImageString.value();
        if (data.size() > 16 * 1024 * 1024) return std::nullopt;
        constexpr std::string_view marker = "base64,";
        if (auto at = data.substr(0, 40).find(marker); at != std::string_view::npos) data.remove_prefix(at + marker.size());
        return data;
    }

    UnityEngine::Sprite* GetCoverImage(Playlist* playlist) {
        if (!playlist) return GetDefaultCoverImage();
        // changes to playlist cover should change index as well
        if (playlist->imageIndex >= 0 && static_cast<size_t>(playlist->imageIndex) < loadedImages.size())
            return loadedImages[playlist->imageIndex];
        // index is -1 with unloaded or default cover image
        auto& json = playlist->playlistJSON;
        if (auto data = CoverData(json)) {
            std::string_view imageBase64 = *data;
            // return loaded image if existing
            if (auto sprite = HasCachedSprite(imageBase64)) {
                LOG_DETAIL("Returning loaded image");
                int index = std::find(loadedImages.begin(), loadedImages.end(), sprite) - loadedImages.begin();
                playlist->imageIndex = index;
                return sprite;
            }
            // check image type
            std::string imgType = GetBase64ImageType(imageBase64);
            if (imgType != ".png" && imgType != ".jpg") {
                LOG_ERROR("Unsupported image type {}", imgType);
                return GetDefaultCoverImage();
            }
            // Decode a validated image for display.
            auto texture = UnityEngine::Texture2D::New_ctor(1, 1, UnityEngine::TextureFormat::RGBA32, false, false);
            LOG_DETAIL("Loading image of playlist {}", playlist->name);
            try {
                auto decoded = System::Convert::FromBase64String(imageBase64);
                if (!IsSafeCoverImage(std::span<const uint8_t>(decoded.begin(), decoded.size())) || !UnityEngine::ImageConversion::LoadImage(texture, decoded)) {
                    UnityEngine::Object::Destroy(texture);
                    return GetDefaultCoverImage();
                }
            } catch (std::exception const& exc) {
                LOG_ERROR("Error loading image: {}", exc.what());
                UnityEngine::Object::Destroy(texture);
                return GetDefaultCoverImage();
            }
            // Keep the original bytes as the cache key. Normalization is only
            // needed when explicitly saving a cover, not when displaying it.
            ProcessImage(texture, false);
            auto sprite = UnityEngine::Sprite::Create(
                texture,
                UnityEngine::Rect(0, 0, texture->get_width(), texture->get_height()),
                {0.5, 0.5},
                1024,
                1,
                UnityEngine::SpriteMeshType::FullRect,
                {0, 0, 0, 0},
                false
            );
            CacheSprite(sprite, std::string(imageBase64));
            playlist->imageIndex = loadedImages.size();
            loadedImages.emplace_back(sprite);
            return sprite;
        }
        playlist->imageIndex = -1;
        return GetDefaultCoverImage();
    }

    void DeleteLoadedImage(int index) {
        if (index < 0 || static_cast<size_t>(index) >= loadedImages.size()) return;
        auto sprite = loadedImages[index];
        // get path
        auto pathItr = image_paths.find(loadedImages[index]);
        // remove from path map and delete file
        if (pathItr != image_paths.end()) {
            std::error_code error;
            std::filesystem::remove(pathItr->second, error);
            if (error) { LOG_ERROR("Cannot delete cover {}: {}", pathItr->second, error.message()); return; }
        }
        // update image indices of playlists
        for (auto& playlist : GetLoadedPlaylists()) {
            if (playlist->imageIndex == index)
                playlist->imageIndex = -1;
            if (playlist->imageIndex > index)
                playlist->imageIndex--;
        }
        image_paths.erase(sprite);
        // remove from loaded images
        loadedImages.erase(loadedImages.begin() + index);
        RemoveCachedSprite(sprite);
    }

    int AddCoverImage(UnityEngine::Texture2D* texture, std::string const& fileName) {
        GetLoadedImages();
        // downscale and convert to png
        std::string imageString = ProcessImage(texture, true);
        // return existing image if cached
        if (auto sprite = HasCachedSprite(imageString)) {
            int index = std::find(loadedImages.begin(), loadedImages.end(), sprite) - loadedImages.begin();
            return index;
        }
        // remove any directories
        std::string path;
        auto dirPos = fileName.find_last_of("/");
        if (dirPos != std::string::npos)
            path = fileName.substr(dirPos);
        else
            path = fileName;
        // sanitize file name
        path = MetaCore::Strings::SanitizedPath(path);
        if (!path.ends_with(".png"))
            path += ".png";
        while (!UniqueFileName(path, GetCoversPath()))
            path = "_" + path;
        // put in covers path
        path = GetCoversPath() + "/" + path;
        LOG_INFO("Saving image {}", path);
        // save and load
        MetaCore::Engine::WriteTexture(texture, path);
        auto sprite = UnityEngine::Sprite::Create(
            texture,
            UnityEngine::Rect(0, 0, texture->get_width(), texture->get_height()),
            {0.5, 0.5},
            1024,
            1,
            UnityEngine::SpriteMeshType::FullRect,
            {0, 0, 0, 0},
            false
        );
        CacheSprite(sprite, std::move(imageString));
        image_paths.insert({sprite, path});
        loadedImages.emplace_back(sprite);
        return loadedImages.size() - 1;
    }

    // Decoding covers on the main thread stalled the menu, so packs start with
    // the default cover. A worker thread decodes and the game thread only uploads
    // one finished texture per frame.
    struct CoverJob { std::string path, data; };
    struct CoverResult { std::string path, data; std::optional<Covers::Pixels> pixels; };
    static std::mutex coverMutex;
    static std::deque<CoverJob> coverJobs;
    static std::deque<CoverResult> coverResults;
    static bool coverWorkerRunning = false;  // Guarded by coverMutex.
    static bool applyingCovers = false;      // Main thread only.
    static bool coverFolderStale = true;

    static void CoverWorker() {
        setpriority(PRIO_PROCESS, 0, 10);  // Stay out of the game's way.
        while (true) {
            CoverJob job;
            {
                std::lock_guard lock(coverMutex);
                if (coverJobs.empty()) { coverWorkerRunning = false; return; }
                job = std::move(coverJobs.front());
                coverJobs.pop_front();
            }
            std::optional<Covers::Pixels> pixels;
            // An exception leaving this thread would close the game. Without
            // pixels the main thread falls back to Unity's decoder.
            try { pixels = Covers::Decode(job.data); }
            catch (std::exception const& e) { LOG_ERROR("Cannot decode cover {}: {}", job.path, e.what()); }
            std::lock_guard lock(coverMutex);
            coverResults.push_back({std::move(job.path), std::move(job.data), std::move(pixels)});
        }
    }

    static UnityEngine::Sprite* CreateCoverSprite(Playlist* playlist, const CoverResult& result) {
        // Unity's decoder is the fallback when the system one gave nothing.
        if (HasCachedSprite(result.data) || !result.pixels) return GetCoverImage(playlist);
        const auto& image = *result.pixels;
        auto texture = UnityEngine::Texture2D::New_ctor(image.width, image.height, UnityEngine::TextureFormat::RGBA32, false, false);
        texture->LoadRawTextureData(System::IntPtr(const_cast<uint8_t*>(image.rgba.data())), static_cast<int>(image.rgba.size()));
        texture->Apply();
        auto sprite = UnityEngine::Sprite::Create(texture, UnityEngine::Rect(0, 0, image.width, image.height),
            {0.5, 0.5}, 1024, 1, UnityEngine::SpriteMeshType::FullRect, {0, 0, 0, 0}, false);
        CacheSprite(sprite, result.data);
        playlist->imageIndex = loadedImages.size();
        loadedImages.emplace_back(sprite);
        return sprite;
    }

    static void ApplyDecodedCover() {
        std::optional<CoverResult> result;
        bool more;
        {
            std::lock_guard lock(coverMutex);
            if (!coverResults.empty()) {
                result = std::move(coverResults.front());
                coverResults.pop_front();
            }
            more = coverWorkerRunning || !coverResults.empty();
        }
        if (result) {
            const auto found = path_playlists.find(result->path);
            if (found != path_playlists.end() && found->second) {
                auto playlist = found->second;
                const auto current = CoverData(playlist->playlistJSON);
                auto& pack = playlist->playlistCS;
                if (pack && current && *current == result->data) {
                    auto sprite = CreateCoverSprite(playlist, *result);
                    pack->coverImage = sprite;
                    pack->smallCoverImage = sprite;
                }
            }
        }
        if (more) BSML::MainThreadScheduler::ScheduleNextFrame([] { ApplyDecodedCover(); });
        else applyingCovers = false;
    }

    static void StartCoverWork(std::vector<CoverJob>& jobs) {
        if (jobs.empty()) return;
        {
            std::lock_guard lock(coverMutex);
            for (auto& job : jobs) coverJobs.push_back(std::move(job));
            if (!coverWorkerRunning) {
                coverWorkerRunning = true;
                // Without a worker the packs keep the default cover.
                try { std::thread(CoverWorker).detach(); }
                catch (std::system_error const& e) {
                    coverWorkerRunning = false;
                    LOG_ERROR("Cannot start the cover worker: {}", e.what());
                }
            }
        }
        if (!applyingCovers) {
            applyingCovers = true;
            BSML::MainThreadScheduler::ScheduleNextFrame([] { ApplyDecodedCover(); });
        }
    }

    void LoadCoverImages() {
        coverFolderStale = false;
        // ensure path exists
        auto imagePath = GetCoversPath();
        if (!std::filesystem::is_directory(imagePath))
            return;
        std::vector<std::filesystem::path> paths;
        // iterate through all image files
        for (auto const& file : std::filesystem::directory_iterator(imagePath)) {
            if (!file.is_directory())
                paths.emplace_back(file.path());
        }
        for (auto path : paths) {
            std::string extension = path.extension().string();
            LOWER(extension);
            // check file extension
            if (extension != ".jpg" && extension != ".png") continue;
            auto stamp = Incremental::FileStamp(path);
            if (coverIndex.Plan(path.string(), stamp, 0) == Incremental::Action::Reuse) continue;
            // Use the original encoded bytes as the sprite cache key.
            std::string encoded;
            try { encoded = Files::ReadText(path, 16 * 1024 * 1024); }
            catch (const std::exception& e) { LOG_ERROR("Skipping cover {}: {}", path.string(), e.what()); continue; }
            ArrayW<uint8_t> bytes(encoded.size());
            std::copy(encoded.begin(), encoded.end(), bytes.begin());
            if (!IsSafeCoverImage(std::span<const uint8_t>(bytes.begin(), bytes.size()))) continue;
            std::string imageString = System::Convert::ToBase64String(bytes);
            if (auto sprite = HasCachedSprite(imageString)) {
                // A playlist already shows this image; remember which file backs it.
                image_paths.emplace(sprite, path.string());
                coverIndex.Commit(path.string(), Incremental::FileStamp(path), 0);
                continue;
            }
            // Decode only on a cache miss; never rewrite the source image.
            auto texture = UnityEngine::Texture2D::New_ctor(1, 1, UnityEngine::TextureFormat::RGBA32, false, false);
            try {
                if (!UnityEngine::ImageConversion::LoadImage(texture, bytes)) {
                    UnityEngine::Object::Destroy(texture); continue;
                }
            } catch (std::exception const& exc) {
                LOG_ERROR("Error loading image: {}", exc.what());
                UnityEngine::Object::Destroy(texture);
                continue;
            }
            // Resize for display without encoding PNG or overwriting the source.
            ProcessImage(texture, false);
            LOG_DETAIL("Loading image {}", path.string());
            auto sprite = UnityEngine::Sprite::Create(
                texture,
                UnityEngine::Rect(0, 0, texture->get_width(), texture->get_height()),
                {0.5, 0.5},
                1024,
                1,
                UnityEngine::SpriteMeshType::FullRect,
                {0, 0, 0, 0},
                false
            );
            CacheSprite(sprite, std::move(imageString));
            image_paths.insert({sprite, path});
            loadedImages.emplace_back(sprite);
            coverIndex.Commit(path.string(), Incremental::FileStamp(path), 0);
        }
    }

    std::vector<UnityEngine::Sprite*> const& GetLoadedImages() {
        // The covers folder is only needed to choose a cover, not to start the game.
        if (coverFolderStale) LoadCoverImages();
        return loadedImages;
    }

    void ClearLoadedImages() {
        coverIndex.Clear();
        coverFolderStale = true;
        {
            std::lock_guard lock(coverMutex);
            coverJobs.clear();
            coverResults.clear();
        }
        applyingCovers = false;
        for (auto& [path, playlist] : path_playlists) if (playlist) playlist->imageIndex = -1;
        loadedImages.clear();
        image_paths.clear();
        ClearCachedSprites();
    }

    struct ParsedPlaylist {
        std::optional<Incremental::Stamp> stamp;
        std::optional<BPList> list;
        std::string error;
    };
    // Native only: runs on worker threads.
    static ParsedPlaylist ParsePlaylist(const std::string& path) {
        ParsedPlaylist result;
        // Taken before reading, so a concurrent write is seen on the next refresh.
        result.stamp = Incremental::FileStamp(path);
        try {
            auto text = Files::ReadText(path);
            rapidjson::Document document;
            document.Parse<rapidjson::kParseValidateEncodingFlag>(text.data(), text.size());
            if (document.HasParseError() || !document.IsObject()) throw std::runtime_error("Invalid playlist object");
            BPList list;
            BPList::Deserialize(&list, document);
            result.list = std::move(list);
        } catch (std::exception const& err) {
            result.error = err.what();
        }
        return result;
    }
    static void ParseAhead(std::vector<std::pair<const std::string, ParsedPlaylist>*>& files) {
        std::atomic<size_t> next{0};
        auto work = [&] {
            for (size_t i; (i = next++) < files.size();) files[i]->second = ParsePlaylist(files[i]->first);
        };
        std::vector<std::thread> helpers;
        try {
            while (helpers.size() < 3 && helpers.size() + 1 < files.size()) helpers.emplace_back(work);
        } catch (const std::system_error&) {}  // Fewer helpers only means slower.
        work();
        for (auto& helper : helpers) helper.join();
    }

    void LoadPlaylists(CustomBeatmapLevelsRepository* customBeatmapLevelsRepository, bool fullReload) {
        if (!customBeatmapLevelsRepository) return;
        fullReload = std::exchange(forceNextRefresh, false) || fullReload;
        const auto generation = CatalogGeneration();
        lookupMemo.Begin(generation, !hasLoaded || fullReload);
        if (!hasLoaded) { refreshIndex.Clear(); fullReload = true; }
        if (fullReload) coverIndex.Clear();
        size_t parsed = 0, rebound = 0, reused = 0;
        const auto scanStart = std::chrono::steady_clock::now();
        auto scan = Legacy::Scan(GetPlaylistsPath(), [](const auto& path, const auto& error) {
            LOG_ERROR("BMBF migration kept original {}: {}", path.string(), error.message());
        });
        // Files added to the covers folder are picked up when it is next needed.
        coverFolderStale = true;
        LOG_INFO("Playlist scan/migration {} us ({} files, {} migrated, {} issues)",
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - scanStart).count(),
            scan.files.size(), scan.migrated, scan.issues);
        // clear playlists if requested
        if (fullReload) {
            for (auto& pair : path_playlists)
                MarkPlaylistForReload(pair.second);
        }
        // ensure path exists
        auto path = GetPlaylistsPath();
        if (!std::filesystem::exists(path) || !std::filesystem::is_directory(path))
            return;
        // clear out old playlists if showDefaults is off
        if (!IsPlaylistShown("Defaults")) {
            LOG_INFO("Removing default playlists from being shown");
            customBeatmapLevelsRepository->RemoveLevelPack(API::Loading::GetCustomLevelPack());
            customBeatmapLevelsRepository->RemoveLevelPack(API::Loading::GetCustomWIPLevelPack());
        }
        // create set of playlists that aren't found when loading
        std::unordered_set<std::string> removedPaths{};
        auto orderVec = getConfig().Order.GetValue();
        for (auto& path : orderVec)
            removedPaths.insert(path);
        // create array for playlists
        std::vector<CustomLevelPack*> sortedPlaylists(orderVec.size());
        auto place = [&](const std::string& file, CustomLevelPack* pack) {
            const auto position = Incremental::EnsureOrder(orderVec, file);
            if (position >= sortedPlaylists.size()) sortedPlaylists.resize(position + 1);
            sortedPlaylists[position] = pack;
        };
        std::vector<CoverJob> waitingCovers;
        std::unordered_map<std::string, ParsedPlaylist> ahead;
        for (auto const& file : scan.files) {
            auto path = file.string();
            auto known = path_playlists.find(path);
            auto playlist = known == path_playlists.end() ? nullptr : known->second;
            if (!playlist || refreshIndex.Plan(path, Incremental::FileStamp(path), generation,
                    fullReload || needsReloadPlaylists.contains(playlist)) == Incremental::Action::Parse)
                ahead.try_emplace(path);
        }
        std::vector<std::pair<const std::string, ParsedPlaylist>*> queued;
        for (auto& entry : ahead) queued.push_back(&entry);
        ParseAhead(queued);
        // iterate through all playlist files
        for (auto const& file : scan.files) {
            {
                Playlist* playlist = nullptr;
                // check if playlist has been loaded already
                auto path = file.string();
                auto path_iter = path_playlists.find(path);
                if (path_iter != path_playlists.end())
                    playlist = path_iter->second;
                auto read = ahead.find(path);
                const bool wasRead = read != ahead.end();
                auto stamp = wasRead ? read->second.stamp : Incremental::FileStamp(path);
                auto action = wasRead ? Incremental::Action::Parse
                    : refreshIndex.Plan(path, stamp, generation, fullReload || needsReloadPlaylists.contains(playlist));
                // File changes parse JSON; catalog changes only rebind membership.
                if (playlist && action != Incremental::Action::Parse) {
                    if (action == Incremental::Action::Rebind) {
                        if (BindSongs(playlist) && Incremental::FileStamp(path) == stamp) {
                            playlist->Save(); stamp = Incremental::FileStamp(path);
                        }
                        ++rebound;
                    } else ++reused;
                    refreshIndex.Commit(path, stamp, generation);
                    // check if playlist should be added
                    // check if playlist needs to be reloaded
                    if (IsPlaylistShown(playlist->path)) {
                        place(playlist->path, playlist->playlistCS);
                    }
                } else {
                    ++parsed;
                    // only create a new playlist if one doesn't exist
                    // if one does, its contents will simply be overwritten with the reloaded data
                    if (!playlist)
                        playlist = new Playlist();
                    else {
                        needsReloadPlaylists.erase(playlist);
                        // clear cached data in playlist object
                        playlist->imageIndex = -1;
                    }
                    // get playlist object from file
                    auto result = wasRead ? std::move(read->second) : ParsePlaylist(path);
                    const bool success = result.list.has_value();
                    if (success) playlist->playlistJSON = std::move(*result.list);
                    else LOG_ERROR("Error loading playlist {}: {}", path, result.error);
                    if (success) {
                        playlist->name = playlist->playlistJSON.PlaylistTitle;
                        playlist->path = path;
                        path_playlists.insert({playlist->path, playlist});
                        // create playlist object
                        std::string id = "custom_levelPack_" + playlist->path;
                        const auto data = CoverData(playlist->playlistJSON);
                        const bool decodeLater = data && !HasCachedSprite(*data);
                        if (decodeLater) waitingCovers.push_back({path, std::string(*data)});
                        CustomLevelPack* beatmapLevelPack = CustomLevelPack::New(id, playlist->name,
                            decodeLater ? GetDefaultCoverImage() : GetCoverImage(playlist));
                        playlist->playlistCS = beatmapLevelPack;
                        // Preserve cached JSON and canonical level IDs; write only real corrections.
                        if (BindSongs(playlist) && Incremental::FileStamp(path) == stamp) {
                            playlist->Save(); stamp = Incremental::FileStamp(path);
                        }
                        refreshIndex.Commit(path, stamp, generation);
                        // add the playlist to the sorted array
                        if (IsPlaylistShown(playlist->path)) {
                            place(playlist->path, beatmapLevelPack);
                        }
                    } else {
                        needsReloadPlaylists.erase(playlist);
                        path_playlists.erase(path);
                        refreshIndex.Forget(path);
                        delete playlist;
                        playlist = nullptr;
                    }
                }
                // keep path in order config if loaded
                if (playlist && removedPaths.contains(path))
                    removedPaths.erase(path);
            }
        }
        // A missing or malformed file must not publish its old pack again.
        for (const auto& removed : removedPaths) {
            auto position = std::find(orderVec.begin(), orderVec.end(), removed);
            if (position != orderVec.end()) sortedPlaylists[position - orderVec.begin()] = nullptr;
        }
        // add playlists to game in sorted order
        for (auto beatmapLevelPack : sortedPlaylists) {
            if (beatmapLevelPack)
                customBeatmapLevelsRepository->AddLevelPack(beatmapLevelPack);
        }
        // remove paths in order config that were not loaded
        for (auto& path : removedPaths) {
            std::erase(orderVec, path);
            // delete them if they were still loaded as well
            auto pathItr = path_playlists.find(path);
            if (pathItr != path_playlists.end()) {
                needsReloadPlaylists.erase(pathItr->second);
                delete pathItr->second;
                path_playlists.erase(pathItr);
                refreshIndex.Forget(path);
            }
        }
        if (getConfig().Order.GetValue() != orderVec) getConfig().Order.SetValue(orderVec);
        hasLoaded = true;
        const size_t coversWaiting = waitingCovers.size();
        StartCoverWork(waitingCovers);
        LOG_INFO("Playlists refreshed in {} us: {} parsed, {} rebound, {} reused, {} covers pending",
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - scanStart).count(),
            parsed, rebound, reused, coversWaiting);
    }

    std::vector<Playlist*> GetLoadedPlaylists() {
        // create return vector with base size
        std::vector<Playlist*> playlistArray(getConfig().Order.GetValue().size());
        for (auto& pair : path_playlists) {
            auto& playlist = pair.second;
            int idx = GetPlaylistIndex(playlist->path);
            if (idx >= 0)
                playlistArray[idx] = playlist;
            else
                playlistArray.push_back(playlist);
        }
        // remove empty slots
        for (auto itr = playlistArray.begin(); itr != playlistArray.end();) {
            if (*itr == nullptr)
                itr = playlistArray.erase(itr);
            else
                itr++;
        }
        return playlistArray;
    }

    Playlist* GetPlaylist(std::string const& path) {
        auto iter = path_playlists.find(path);
        if (iter == path_playlists.end())
            return nullptr;
        return iter->second;
    }

    Playlist* GetPlaylistWithPrefix(std::string const& id) {
        static int const prefixLength = std::string(CustomLevelPackPrefixID).length();
        if (id.starts_with(CustomLevelPackPrefixID))
            return GetPlaylist(id.substr(prefixLength));
        return nullptr;
    }

    int GetPlaylistIndex(std::string const& path, bool add) {
        auto orderVec = getConfig().Order.GetValue();
        // find index of playlist title in config
        for (int i = 0; i < orderVec.size(); i++) {
            if (orderVec[i] == path)
                return i;
        }
        // add to end of config if not found
        if (add) {
            orderVec.push_back(path);
            getConfig().Order.SetValue(orderVec);
        }
        return -1;
    }

    bool IsPlaylistShown(std::string const& path) {
        bool shown = true;
        for (auto& pair : playlistFilters)
            shown = shown && pair.second(path);
        return shown;
    }

    void AddPlaylistFilter(modloader::ModInfo mod, std::function<bool(std::string const& path)> func) {
        playlistFilters.emplace_back(std::make_pair(mod, func));
    }

    void RemovePlaylistFilters(modloader::ModInfo mod) {
        for (auto itr = playlistFilters.begin(); itr != playlistFilters.end();) {
            if (itr->first.id == mod.id && itr->first.version == mod.version)
                itr = playlistFilters.erase(itr);
            else
                itr++;
        }
    }

    std::pair<std::string, Playlist*>
    AddPlaylist(std::string const& title, std::string const& author, UnityEngine::Sprite* coverImage, bool reloadPlaylists) {
        // create playlist with info
        auto newPlaylist = BPList();
        newPlaylist.PlaylistTitle = title;
        if (author != "")
            newPlaylist.PlaylistAuthor = author;
        if (coverImage) {
            auto bytes = UnityEngine::ImageConversion::EncodeToPNG(coverImage->get_texture());
            newPlaylist.ImageString = System::Convert::ToBase64String(bytes);
        }
        // add bplist
        return AddPlaylist(newPlaylist, reloadPlaylists);
    }

    std::pair<std::string, Playlist*> AddPlaylist(BPList playlist, bool reloadPlaylists) {
        // save playlist
        std::string path = GetNewPlaylistPath(playlist.PlaylistTitle);
        Playlist* ret = nullptr;
        if (!Files::WriteAtomic(path, WriteToString(playlist))) {
            // Nothing to reload. Callers get no playlist and must cope with it.
            LOG_ERROR("Cannot save new playlist {}", path);
            return {path, ret};
        }
        if (reloadPlaylists) {
            ReloadPlaylists();
            ret = GetPlaylist(path);
            if (!ret) LOG_ERROR("New playlist {} was saved but not loaded", path);
        }
        return {path, ret};
    }

    // Other mods pass on whatever AddPlaylist or GetPlaylist returned, also when it is
    // no playlist at all. None of these functions may crash the game because of that.
    void MovePlaylist(Playlist* playlist, int index) {
        if (!playlist) return;
        int originalIndex = GetPlaylistIndex(playlist->path);
        if (originalIndex < 0) {
            LOG_ERROR("Attempting to move unloaded playlist");
            return;
        }
        auto orderVec = getConfig().Order.GetValue();
        orderVec.erase(orderVec.begin() + originalIndex);
        orderVec.insert(orderVec.begin() + index, playlist->path);
        getConfig().Order.SetValue(orderVec);
    }

    void RenamePlaylist(Playlist* playlist, std::string const& title) {
        if (!playlist) return;
        // edit variables
        playlist->name = title;
        playlist->playlistJSON.PlaylistTitle = title;
        // rename playlist ingame
        auto& levelPack = playlist->playlistCS;
        if (levelPack) {
            levelPack->packName = title;
            levelPack->shortPackName = title;
        }
        // save changes
        playlist->Save();
    }

    void ChangePlaylistCover(Playlist* playlist, int index) {
        if (!playlist || (index >= 0 && static_cast<size_t>(index) >= loadedImages.size())) return;
        UnityEngine::Sprite* newCover = nullptr;
        // update json image string
        auto& json = playlist->playlistJSON;
        if (index < 0) {
            newCover = GetDefaultCoverImage();
            // don't save string for default cover
            json.ImageString = std::nullopt;
        } else {
            newCover = GetLoadedImages()[index];
            // save image base 64
            auto bytes = UnityEngine::ImageConversion::EncodeToPNG(newCover->get_texture());
            json.ImageString = System::Convert::ToBase64String(bytes);
        }
        playlist->imageIndex = index;
        // change cover ingame
        auto& levelPack = playlist->playlistCS;
        if (levelPack) {
            levelPack->coverImage = newCover;
            levelPack->smallCoverImage = newCover;
        }
        playlist->Save();
    }

    void DeletePlaylist(Playlist* playlist) {
        if (!playlist) return;
        // remove from map
        auto path_iter = path_playlists.find(playlist->path);
        if (path_iter == path_playlists.end()) {
            LOG_ERROR("Could not find playlist by path");
            return;
        }
        path_playlists.erase(path_iter);
        // delete file
        std::error_code error;
        std::filesystem::remove(playlist->path, error);
        if (error) LOG_ERROR("Cannot delete playlist {}: {}", playlist->path, error.message());
        // remove name from order config
        int orderIndex = GetPlaylistIndex(playlist->path);
        auto orderVec = getConfig().Order.GetValue();
        if (orderIndex >= 0)
            orderVec.erase(orderVec.begin() + orderIndex);
        else if (!orderVec.empty())
            orderVec.erase(orderVec.end() - 1);
        getConfig().Order.SetValue(orderVec);
        // delete playlist object
        delete playlist;
    }

    void ReloadPlaylists(bool fullReload) {
        if (!hasLoaded)
            return;
        // handle full reload here since songloader's full refesh isn't carried through
        // also, we don't want to always full reload songs at the same time as playlists
        if (fullReload) {
            forceNextRefresh = true;
            for (auto& pair : path_playlists)
                MarkPlaylistForReload(pair.second);
        }
        API::Loading::RefreshLevelPacks();
    }

    void MarkPlaylistForReload(Playlist* playlist) {
        if (!playlist) return;
        needsReloadPlaylists.insert(playlist);
    }

    int PlaylistHasMissingSongs(Playlist* playlist) {
        if (!playlist) return 0;
        const auto present = ResolvedIds(playlist);
        int songsMissing = 0;
        for (auto& song : playlist->playlistJSON.Songs)
            if (!present.contains(LowerId(song.LevelID))) ++songsMissing;
        return songsMissing;
    }

    struct GetBeatmapsForDownloadRequest : WebUtils::GenericRequest<BeatSaver::API::BeatmapMapResponse> {
        GetBeatmapsForDownloadRequest(std::span<std::string> hashes) :
            GenericRequest(BeatSaver::API::GetBeatmapsByHashesURLOptions(hashes)),
            hashes(hashes.begin(), hashes.end()) {}

        BeatSaver::API::BeatmapDownloadInfo GetDownload(std::string const& hash) {
            std::optional<BeatSaver::Models::Beatmap> foundMap = std::nullopt;
            for (auto& [key, map] : *targetResponse.responseData) {
                for (auto& version : map.Versions) {
                    if (MetaCore::Strings::IEquals(version.Hash, hash))
                        return {map, version};
                }
                if (MetaCore::Strings::IEquals(key, hash))
                    foundMap = map;
            }
            if (foundMap)
                logger.warn("failed to find version of beatmap with hash {}, attempting alternative download", hash);
            else
                logger.warn("failed to find beatmap with hash {}, attempting download anyway", hash);
            std::string key = foundMap ? foundMap->Id : hash;
            std::string folder = foundMap ? foundMap->CreateFolderName() : hash;
            return {key, fmt::format(BEATSAVER_CDN_URL "/{}.zip", hash), folder};
        }
        std::vector<BeatSaver::API::BeatmapDownloadInfo> GetDownloads() {
            std::vector<BeatSaver::API::BeatmapDownloadInfo> ret;
            for (auto& hash : hashes)
                ret.emplace_back(GetDownload(hash));
            return ret;
        }

        std::vector<std::string> hashes;
    };

    void DownloadMissingSongsFromPlaylist(Playlist* playlist, std::function<void()> onFinished, std::function<void(int, int)> onProgress) {
        if (!onFinished) onFinished = [] {};
        if (!onProgress) onProgress = [](int, int) {};
        if (!playlist) {
            // PlaylistDownloader does this when the playlist could not be added.
            LOG_ERROR("No playlist to download songs for");
            onFinished();
            return;
        }
        // find all the songs needing downloads
        const auto present = ResolvedIds(playlist);
        std::vector<std::string> songsToGet;
        for (auto& song : playlist->playlistJSON.Songs)
            if (!present.contains(LowerId(song.LevelID)))
                songsToGet.emplace_back(MetaCore::Songs::GetHash(song.LevelID));

        if (songsToGet.empty()) {
            onFinished();
            return;
        }
        onProgress(songsToGet.size(), 0);

        using Retry = WebUtils::RatelimitedDispatcher::RetryOptions;
        auto requester = new WebUtils::RatelimitedDispatcher();
        auto completed = new std::atomic_int(0);

        auto increment = [completed, onProgress, total = songsToGet.size()](int songs = 1) {
            int num = (*completed += songs);
            BSML::MainThreadScheduler::Schedule([onProgress = std::move(onProgress), num, total]() { onProgress(total, num); });
        };

        requester->downloader = BeatSaver::API::GetBeatsaverDownloader();
        requester->maxConcurrentRequests = 4;
        // Callbacks may run on several download threads.
        auto attempts = std::make_shared<std::pair<std::mutex, std::unordered_map<WebUtils::IRequest*, int>>>();
        requester->onRequestFinished = [requester, increment, attempts](bool success, WebUtils::IRequest* request) -> std::optional<Retry> {
            if (!success) {
                auto response = request->TargetResponse;
                auto http = response->HttpCode;
                auto curl = response->CurlStatus;
                logger.error("{} request failed {} {}", request->URL.fullURl(), http, curl);
                const bool temporary = curl != 0 || http == 408 || http == 429 || http >= 500 || (http >= 200 && http < 300);
                if (temporary) {
                    std::lock_guard lock(attempts->first);
                    const int attempt = ++attempts->second[request];
                    if (attempt <= 3) return Retry{std::chrono::seconds(attempt * attempt)};
                }
                // not retrying, mark as done
                auto metadata = dynamic_cast<GetBeatmapsForDownloadRequest*>(request);
                increment(metadata ? static_cast<int>(metadata->hashes.size()) : 1);
                return std::nullopt;
            }
            // add download requests if it was a get request
            if (auto cast = dynamic_cast<GetBeatmapsForDownloadRequest*>(request)) {
                for (auto& download : cast->GetDownloads())
                    requester->AddRequest(BeatSaver::API::CreateDownloadBeatmapRequest(download));
            } else if (auto cast = dynamic_cast<BeatSaver::API::DownloadBeatmapRequest*>(request))
                increment();

            return std::nullopt;
        };
        requester->allFinished = [requester, completed, onFinished = std::move(onFinished)](auto) {
            BSML::MainThreadScheduler::Schedule([requester, completed, onFinished = std::move(onFinished)]() {
                delete requester;
                delete completed;
                onFinished();
            });
        };

        for (int i = 0; i < songsToGet.size(); i += 50) {
            auto span = std::span(songsToGet).subspan(i, std::min(50, (int) songsToGet.size() - i));
            requester->AddRequest(std::make_unique<GetBeatmapsForDownloadRequest>(span));
        }

        requester->StartDispatchIfNeeded();
    }

    void RemoveMissingSongsFromPlaylist(Playlist* playlist) {
        if (!playlist) return;
        // store exisiting songs in a new vector to replace the song list with
        std::vector<BPSong> existingSongs = {};
        for (auto& song : playlist->playlistJSON.Songs) {
            if (FindLevel(song.LevelID))
                existingSongs.push_back(song);
            else if (song.SongName.has_value())
                LOG_INFO("Removing song {} from playlist {}", song.SongName.value(), playlist->name);
            else
                LOG_INFO("Removing song with id {} from playlist {}", song.LevelID, playlist->name);
        }
        // set the songs of the playlist to only those found
        playlist->playlistJSON.Songs = existingSongs;
        playlist->Save();
    }

    void AddSongToPlaylist(Playlist* playlist, BeatmapLevel* level) {
        if (!playlist || !level)
            return;
        // add song to cs object
        auto& pack = playlist->playlistCS;
        if (!pack)
            return;
        ArrayW<BeatmapLevel*> levelList(pack->_beatmapLevels);
        ArrayW<BeatmapLevel*> newLevels(levelList.size() + 1);
        for (int i = 0; i < levelList.size(); i++) {
            auto currentLevel = levelList[i];
            if (currentLevel->levelID->Equals(level->levelID))
                return;
            newLevels[i] = currentLevel;
        }
        newLevels[levelList.size()] = level;

        pack->SetLevels(newLevels);
        // update json object
        auto& json = playlist->playlistJSON;
        // add a blank song
        auto& songJson = json.Songs.emplace_back();
        // set info
        songJson.Hash = MetaCore::Songs::GetHash(level);
        songJson.LevelID = (std::string) level->levelID;
        songJson.SongName = level->songName;
        // write to file
        playlist->Save();
    }

    void RemoveSongFromPlaylist(Playlist* playlist, BeatmapLevel* level) {
        if (!playlist || !level || !playlist->playlistCS) return;
        CustomLevelPack* pack = playlist->playlistCS;
        auto levelList = pack->_beatmapLevels;
        if (!levelList) return;
        std::vector<BeatmapLevel*> kept;
        kept.reserve(levelList.size());
        bool removed = false;
        for (auto current : levelList) {
            if (current && current->levelID == level->levelID) removed = true;
            else if (current) kept.push_back(current);
        }
        if (!removed) return;  // Expected for most playlists when removing everywhere.
        pack->SetLevels(kept);
        // update json object
        auto& json = playlist->playlistJSON;
        // find song by id and remove
        for (auto itr = json.Songs.begin(); itr != json.Songs.end(); ++itr) {
            auto& song = *itr;
            if (MetaCore::Strings::IEquals(song.LevelID, level->levelID)) {
                json.Songs.erase(itr);
                // only erase
                break;
            }
        }
        // write to file
        playlist->Save();
    }

    void RemoveSongFromAllPlaylists(BeatmapLevel* level) {
        for (auto& pair : path_playlists)
            RemoveSongFromPlaylist(pair.second, level);
    }

    void SetSongIndex(Playlist* playlist, BeatmapLevel* level, int index) {
        if (!playlist || !level)
            return;
        // remove song from cs object
        auto& pack = playlist->playlistCS;
        if (!pack)
            return;
        ArrayW<BeatmapLevel*> levelList(pack->_beatmapLevels);
        if (index >= levelList.size() || index < 0)
            return;
        ArrayW<BeatmapLevel*> newLevels(levelList.size());
        bool found = false;
        // ensure we traverse the whole of both lists
        for (int i = 0, j = 0; i < newLevels.size() || j < levelList.size(); i++) {
            // skip past level in original list, but only the first time
            if (j < levelList.size() && levelList[j]->levelID->Equals(level->levelID) && !found) {
                j++;
                found = true;
            }
            // shift backwards in original list when inserting level
            if (i == index) {
                j--;
                newLevels[i] = level;
            } else if (i < newLevels.size())
                newLevels[i] = levelList[j];
            j++;
        }
        if (found)
            pack->SetLevels(newLevels);
        else {
            LOG_ERROR("Could not find song to be moved!");
            return;
        }
        // update json object
        auto& songs = playlist->playlistJSON.Songs;
        // find songs by id
        int removeIndex = -1;
        auto replacedLevelID = levelList[index]->levelID;
        int replacedLevelIndex = -1;
        for (int i = 0; i < songs.size(); i++) {
            auto& song = songs[i];
            if (MetaCore::Strings::IEquals(song.LevelID, level->levelID))
                removeIndex = i;
            if (MetaCore::Strings::IEquals(song.LevelID, replacedLevelID))
                replacedLevelIndex = i;
            if (removeIndex >= 0 && replacedLevelIndex >= 0)
                break;
        }
        if (removeIndex < 0 || replacedLevelIndex < 0) {
            LOG_ERROR("Moved song has no playlist entry");
            return;
        }
        // preserve existing song entry
        auto songJson = songs[removeIndex];
        if (!songJson.SongName.has_value())
            songJson.SongName = level->songName;
        songs.erase(songs.begin() + removeIndex);
        // insert it such that the entry is now at the previous index of what it replaced
        songs.insert(songs.begin() + replacedLevelIndex, songJson);
        // write to file
        playlist->Save();
    }
}

// Optional bridge: invalidate once, without starting a second SongCore refresh.
extern "C" __attribute__((visibility("default"))) void PlaylistCoreFast_InvalidateForNextRefresh() noexcept {
    PlaylistCore::forceNextRefresh = true;
}
