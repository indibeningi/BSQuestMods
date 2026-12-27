#pragma once

#include <optional>
#include <string>
#include <filesystem>
#include <span>
#include <memory>
#include "Utils/SelectiveCache.hpp"
#include "beatsaber-hook/shared/config/rapidjson-utils.hpp"

namespace SongCore::Utils {
    struct CachedSongData : SelectiveCacheRecord {
        /// @brief serializes the data to a rapidjson value using the provided allocator
        rapidjson::Value Serialize(rapidjson::Document::AllocatorType& allocator) const;

        /// @brief deserializes the songdata from a provided value
        /// @return true if deserialization was succesful, false if something required wasn't found
        bool Deserialize(rapidjson::Value const& value);
    };

    // Catalogue scopes reuse Info.dat hints; verified scopes check dependencies.
    // No filesystem snapshot is created until it is actually needed.
    struct MapCacheContext;
    struct SongCacheReadScope {
        std::unique_ptr<MapCacheContext> context;
        MapCacheContext* previous = nullptr;
        explicit SongCacheReadScope(const std::filesystem::path& path, bool catalog = false, bool forceIdentity = false);
        ~SongCacheReadScope();
        SongCacheReadScope(const SongCacheReadScope&) = delete;
        SongCacheReadScope& operator=(const SongCacheReadScope&) = delete;
    };

    bool CachedFileExists(const std::filesystem::path& path);
    bool IsCatalogLoad();
    void SetCatalogInfo(const std::filesystem::path& directory, const std::filesystem::path& info, std::string_view bytes);
    void SetCacheDependencies(const std::filesystem::path& directory,
        std::span<const std::filesystem::path> identity, std::span<const std::filesystem::path> duration);

    /// @brief gets the cached info for the level
    /// @return optional song info entry, if the info isn't able to provided this returns nullopt (i.e. no song found at path)
    std::optional<CachedSongData> GetCachedInfo(std::filesystem::path const& levelPath);

    /// @brief sets the cached info for a path
    void SetCachedInfo(std::filesystem::path const& levelPath, CachedSongData const& newInfo);

    /// @brief just removes cached info if it exists
    void RemoveCachedInfo(std::filesystem::path const& levelPath);

    /// @brief clears all entries from song info cache
    void ClearSongInfoCache();

    /// @brief saves the current state of the cache to disk storage
    void SaveSongInfoCache();

    /// @brief loads the current state of the cache from disk storage
    /// @return boolean whether cache loaded succesfully
    bool LoadSongInfoCache();
}
