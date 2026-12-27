#include "Utils/Cache.hpp"
#include "Utils/FileSnapshot.hpp"
#include "Utils/CatalogCache.hpp"
#include "Utils/CacheSerialization.hpp"
#include "Utils/Errors.hpp"
#include "Utils/Hashing.hpp"
#include "Utils/File.hpp"
#include "logging.hpp"

#include <filesystem>
#include <string>
#include <unordered_map>
#include <fstream>
#include <mutex>
#include <cstdint>
#include <cmath>

#include "paper2_scotland2/shared/utfcpp/source/utf8.h"

namespace SongCore::Utils {
    rapidjson::Value CachedSongData::Serialize(rapidjson::Document::AllocatorType& allocator) const {
        return SerializeCacheRecord(*this, allocator);
    }
    bool CachedSongData::Deserialize(rapidjson::Value const& value) {
        return DeserializeCacheRecord(value, *this);
    }

    static std::shared_mutex _cacheMutex;
    static std::mutex _saveMutex;
    static uint64_t _revision = 0, _savedRevision = 0;
    static std::unordered_map<std::string, CachedSongData> _cachedSongData;
    static std::filesystem::path _cachePath = "/sdcard/ModData/com.beatgames.beatsaber/Mods/SongCore/CachedSongData.json";

    struct MapCacheContext : CatalogCacheSession {
        using CatalogCacheSession::CatalogCacheSession;
    };
    static thread_local MapCacheContext* readingContext = nullptr;
    SongCacheReadScope::SongCacheReadScope(const std::filesystem::path& path, bool catalog, bool forceIdentity)
        : context(std::make_unique<MapCacheContext>(path, catalog, forceIdentity)), previous(readingContext) {
        readingContext = context.get();
    }
    SongCacheReadScope::~SongCacheReadScope() { readingContext = previous; }
    bool CachedFileExists(const std::filesystem::path& path) {
        if (readingContext && (!readingContext->catalog || readingContext->snapshot)) return readingContext->Snapshot().Exists(path);
        return std::filesystem::exists(path);
    }
    bool IsCatalogLoad() { return readingContext && readingContext->catalog; }
    void SetCatalogInfo(const std::filesystem::path& directory, const std::filesystem::path& info, std::string_view bytes) {
        if (readingContext && readingContext->path == directory)
            readingContext->info = CatalogInfoFingerprint(info.filename().generic_string(), bytes);
    }
    void SetCacheDependencies(const std::filesystem::path& path,
        std::span<const std::filesystem::path> identity, std::span<const std::filesystem::path> duration) {
        if (!readingContext || readingContext->path != path) return;
        readingContext->identity.assign(identity.begin(), identity.end());
        readingContext->duration.assign(duration.begin(), duration.end());
        readingContext->selective = true;
        readingContext->prepared = false;
    }
    std::optional<CachedSongData> GetCachedInfo(std::filesystem::path const& levelPath) {
        auto current = readingContext && readingContext->path == levelPath ? readingContext : nullptr;
        // Outside a load scope retain the conservative compatibility behavior.
        auto hash = current ? std::optional<int>{} : GetDirectoryHash(levelPath);
        if (!current && !hash) return std::nullopt;
        if (current) {
            {
                // Warm startup lookups change nothing, so workers can share them.
                std::shared_lock lock(_cacheMutex);
                auto found = _cachedSongData.find(levelPath.string());
                if (found != _cachedSongData.end() && current->CanReuse(found->second)) {
                    auto result = found->second;
                    current->PrepareRead(result);
                    return result;
                }
            }
            // Cold/verified file I/O stays outside the global cache lock, so
            // parallel map workers can capture metadata independently.
            current->PrepareValidation();
        }
        std::unique_lock lock(_cacheMutex);
        auto [entry, inserted] = _cachedSongData.try_emplace(levelPath.string());
        auto old = entry->second;
        if (current) {
            if (!current->Reconcile(entry->second)) return std::nullopt;
        } else ReconcileCache(entry->second, *hash, false, std::nullopt, std::nullopt);
        if (inserted || old != entry->second) ++_revision;
        auto result = entry->second;
        if (current) current->PrepareRead(result);
        return result;
    }

    void SetCachedInfo(std::filesystem::path const& levelPath, CachedSongData const& newInfo) {
        std::unique_lock<std::shared_mutex> lock(_cacheMutex);
        auto old = _cachedSongData.find(levelPath);
        if (old != _cachedSongData.end() && old->second == newInfo) return;
        _cachedSongData[levelPath] = newInfo;
        ++_revision;
    }

    void RemoveCachedInfo(std::filesystem::path const& levelPath) {
        std::unique_lock lock(_cacheMutex);
        if (_cachedSongData.erase(levelPath)) ++_revision;
    }

    void ClearSongInfoCache() {
        std::unique_lock<std::shared_mutex> lock(_cacheMutex);
        _cachedSongData.clear();
        ++_revision;
    }

    void SaveSongInfoCache() {
        // Snapshot under the reader lock; JSON serialization and disk I/O do not
        // block cache updates. A concurrent update stays dirty for the next save.
        std::lock_guard saveLock(_saveMutex);
        std::unordered_map<std::string, CachedSongData> snapshot;
        uint64_t revision;
        {
            std::shared_lock lock(_cacheMutex);
            if (_savedRevision == _revision) return;
            revision = _revision;
            snapshot = _cachedSongData;
        }
        rapidjson::Document doc;
        doc.SetObject();
        auto& allocator = doc.GetAllocator();
        for (auto& [path, data] : snapshot) {
            doc.AddMember(rapidjson::Value(path.c_str(), path.size(), allocator), data.Serialize(allocator), allocator);
        }
        rapidjson::StringBuffer buff;
        rapidjson::Writer writer(buff);
        doc.Accept(writer);
        auto temporary = _cachePath;
        temporary += ".tmp";
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file.write(buff.GetString(), buff.GetLength());
        file.flush();
        bool okay = bool(file);
        file.close();
        if (!okay || file.fail()) { WARNING("Could not write song cache; preserving previous file"); return; }
        std::error_code ec;
        std::filesystem::rename(temporary, _cachePath, ec);
        if (ec) { WARNING("Could not replace song cache: {}", ec.message()); return; }
        std::unique_lock lock(_cacheMutex);
        _savedRevision = revision;
    }

    bool LoadSongInfoCache() {
        // if the file doesn't exist, load should fail
        if (!std::filesystem::exists(_cachePath)) return false;

        bool foundEverything = true;
        std::ifstream file(_cachePath, std::ios::binary | std::ios::ate);
        if (!file) return false;
        const auto size = file.tellg();
        if (size < 0 || size > 64 * 1024 * 1024) return false;
        std::string text(static_cast<size_t>(size), '\0');
        file.seekg(0);
        if (!file.read(text.data(), text.size())) return false;
        if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);

        rapidjson::Document doc;
        doc.Parse(text);
        if (doc.HasParseError()) {
            Utils::PrintJSONError<rapidjson::UTF8<>>(doc, "loading song info cache", text);
            return false;
        }
        if (!doc.IsObject()) return false;
        auto memberEnd = doc.MemberEnd();

        std::unique_lock<std::shared_mutex> lock(_cacheMutex);
        _cachedSongData.clear();
        for (auto itr = doc.MemberBegin(); itr != memberEnd; itr++) {
            std::filesystem::path levelPath = itr->name.Get<std::string>();
            // Validate lazily in GetCachedInfo; do not stat the whole library
            // before discovery has even started. Unused entries are harmless hints.
            if (!itr->value.IsObject() || !_cachedSongData[levelPath].Deserialize(itr->value)) { _cachedSongData.erase(levelPath); foundEverything = false; }
        }
        ++_revision;
        _savedRevision = foundEverything ? _revision : _revision - 1;
        lock.unlock();

        return foundEverything;
    }
}

// Optional POD-only bridge for duration hooks in other mods. Each lookup still
// validates the directory fingerprint (reused within the current map load).
extern "C" __attribute__((visibility("default"))) bool SongCoreFast_TryCachedDuration(const char* directory, float* duration) noexcept {
    if (!directory || !duration) return false;
    try {
        auto info = SongCore::Utils::GetCachedInfo(std::filesystem::path(directory));
        if (!info || !info->songDuration || !std::isfinite(*info->songDuration) || *info->songDuration < 0) return false;
        *duration = *info->songDuration;
        return true;
    } catch (...) { return false; }
}
extern "C" __attribute__((visibility("default"))) void SongCoreFast_StoreDuration(const char* directory, float duration) noexcept {
    if (!directory || !std::isfinite(duration) || duration < 0) return;
    try {
        auto info = SongCore::Utils::GetCachedInfo(std::filesystem::path(directory));
        if (info) { info->songDuration = duration; SongCore::Utils::SetCachedInfo(directory, *info); }
    } catch (...) {}
}
