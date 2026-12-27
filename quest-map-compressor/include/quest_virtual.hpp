#pragma once
#include "song_cache.hpp"
#include "virtual_library.hpp"
#include "virtual_map.hpp"
#include <functional>
#include <string>

namespace GlobalNamespace { class FileSystemPreviewMediaData; }

namespace qmc::quest {
// Lets the game read Zstandard map data. Returns true when SongCore can too, so
// it is safe to create new virtual maps.
bool installVirtualMaps();

// Android's own image codecs; empty where they are missing.
virtualmap::CoverEncoder coverEncoder();

// While alive, the preview data of a virtual map points at its local excerpt, so
// the game loads (or releases) that file and not the song.
class PreviewPath {
public:
    PreviewPath(GlobalNamespace::FileSystemPreviewMediaData* data, bool loading);
    ~PreviewPath();
    PreviewPath(const PreviewPath&) = delete;
    PreviewPath& operator=(const PreviewPath&) = delete;
private:
    GlobalNamespace::FileSystemPreviewMediaData* data{};
    void* original{};
};

// Delivers the song of one map version, from memory or from BeatSaver. Gameplay
// requests go ahead of previews and the newest preview ahead of older ones.
// `done` gets either bytes or an error, on a download thread unless cached. A
// map that has no local preview yet gets one from the downloaded song.
void requestSong(const std::string& hash, const fs::path& map, bool preview, std::function<bool()> cancelled,
                 std::function<void(SongCache::Bytes, std::string)> done);
void cancelSongDownloads();
nlohmann::json songDiagnostics();
}
