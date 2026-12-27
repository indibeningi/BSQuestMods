#include "Utils/Hashing.hpp"
#include "Utils/DirectoryFingerprint.hpp"
#include "Utils/SelectionWork.hpp"
#include "Utils/Sha1Neon.hpp"
#include "CustomJSONData.hpp"
#include "Utils/Cache.hpp"
#include "logging.hpp"
#include <filesystem>

using namespace GlobalNamespace;

namespace SongCore::Utils {
    std::optional<std::string> GetCustomLevelHash(std::filesystem::path const& levelPath, SongCore::CustomJSONData::CustomLevelInfoSaveDataV2* saveData) {
        FAST_DETAIL_LOG(auto start = std::chrono::high_resolution_clock::now());

        // get cached info
        auto cacheData = GetCachedInfo(levelPath);
        if(!cacheData.has_value()) return std::nullopt;

        if (cacheData->sha1.has_value()) {
            DEBUG("GetCustomLevelHash Stop Result {} from cache", *cacheData->sha1);
            return *cacheData->sha1;
        }

        auto infoPath = levelPath / "info.dat";
        if(!CachedFileExists(infoPath)) {
            infoPath = levelPath / "Info.dat";
            if(!CachedFileExists(infoPath)) return std::nullopt;
        }

        auto sha1Neon = SHA1_NEON();
        if (!sha1Neon.updateFile(infoPath)) return std::nullopt;

        for(auto val : saveData->difficultyBeatmapSets) {
            if (!val) return std::nullopt;
            auto difficultyBeatmaps = val->difficultyBeatmaps;
            if (!difficultyBeatmaps) return std::nullopt;
            for(auto difficultyBeatmap : difficultyBeatmaps) {
                if (!difficultyBeatmap) return std::nullopt;
                auto diffPath = levelPath / static_cast<std::string>(difficultyBeatmap->beatmapFilename);
                if(!CachedFileExists(diffPath)) {
                    ERROR("GetCustomLevelHash File {} did not exist", diffPath.string());
                    return std::nullopt;
                }
                if (!sha1Neon.updateFile(diffPath)) return std::nullopt;
            }
        }

        cacheData->sha1 = sha1Neon.finalize();
        SelectionWorkScope::Check();
        SetCachedInfo(levelPath, *cacheData);

        FAST_DETAIL_LOG(std::chrono::milliseconds duration = duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - start));
        DEBUG("GetCustomLevelHash Stop Result {} Time {}", *cacheData->sha1, duration.count());
        return cacheData->sha1;
    }

    std::optional<std::string> GetCustomLevelHash(std::filesystem::path const& levelPath, SongCore::CustomJSONData::CustomBeatmapLevelSaveDataV4* saveData) {
        FAST_DETAIL_LOG(auto start = std::chrono::high_resolution_clock::now());

        // get cached info
        auto cacheData = GetCachedInfo(levelPath);
        if(!cacheData.has_value()) return std::nullopt;

        if (cacheData->sha1.has_value()) {
            DEBUG("GetCustomLevelHash Stop Result {} from cache", *cacheData->sha1);
            return *cacheData->sha1;
        }

        auto infoPath = levelPath / "info.dat";
        if(!CachedFileExists(infoPath)) {
            infoPath = levelPath / "Info.dat";
            if(!CachedFileExists(infoPath)) return std::nullopt;
        }

        auto audioPath = levelPath / static_cast<std::string>(saveData->audio.audioDataFilename);
        if(!CachedFileExists(audioPath)) {
            return std::nullopt;
        }

        auto sha1Neon = SHA1_NEON();
        if (!sha1Neon.updateFile(infoPath)) return std::nullopt;
        if (!sha1Neon.updateFile(audioPath)) return std::nullopt;

        for(auto val : saveData->difficultyBeatmaps) {
            if (!val) return std::nullopt;
            
            auto diffPath = levelPath / static_cast<std::string>(val->beatmapDataFilename);
            if(!CachedFileExists(diffPath)) {
                ERROR("GetCustomLevelHash File {} did not exist", diffPath.string());
                return std::nullopt;
            }
            if (!sha1Neon.updateFile(diffPath)) return std::nullopt;

            auto lightPath = levelPath / static_cast<std::string>(val->lightshowDataFilename);
            if(!CachedFileExists(lightPath)) {
                ERROR("GetCustomLevelHash Lighting File {} did not exist", diffPath.string());
                return std::nullopt;
            }
            if (!sha1Neon.updateFile(lightPath)) return std::nullopt;
        }

        cacheData->sha1 = sha1Neon.finalize();
        SelectionWorkScope::Check();
        SetCachedInfo(levelPath, *cacheData);

        FAST_DETAIL_LOG(std::chrono::milliseconds duration = duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - start));
        DEBUG("GetCustomLevelHash Stop Result {} Time {}", *cacheData->sha1, duration.count());
        return cacheData->sha1;
    }

    std::optional<int> GetDirectoryHash(std::filesystem::path const& directoryPath) {
        return DirectoryFingerprint(directoryPath);
    }
}
