#pragma once
#include "compressor.hpp"
#include "song_cache.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

// A virtual map keeps Info.dat and its cover, stores the referenced map data
// with Zstandard and replaces the song with a small marker. The audio is fetched
// from BeatSaver by map hash when the game asks for it.
namespace qmc::virtualmap {
struct Song {
    std::string mapHash;           // lower-case SongCore/BeatSaver version hash
    std::uint32_t rate{};
    unsigned channels{};
    std::uint64_t samples{};
    std::uint64_t removedBytes{};  // size of the local file the marker replaced
};
// The marker is a two-page Ogg so SongCore reads the right duration from it.
std::string makeMarker(const Song& song);
std::optional<Song> readMarker(const fs::path& file);

// A short excerpt kept beside a virtual map, so its preview plays at once and
// without the network. It is named after the version it was cut from.
inline constexpr double maximumPreviewSeconds = 27;
inline constexpr std::string_view previewPrefix = "qmc-preview-";
std::string previewName(const std::string& hash);
struct PreviewWindow { double start, length; };
// The part of the song that Info.dat asks to preview, kept inside the song.
PreviewWindow previewWindow(double start, double duration, double songSeconds);
// Cuts it from the whole Ogg file in `song`. Returns the bytes written.
std::size_t writePreview(const fs::path& directory, const std::string& hash, const SongCache::Bytes& song, std::atomic_bool& cancel);

// The excerpt of a song that is back on the headset is only in the way.
void removePreviews(const fs::path& directory);

struct Change {
    std::size_t files{};
    std::int64_t bytes{};          // positive: space freed
};
// Lossless and offline. Each file is verified and replaced atomically.
Change compressData(const fs::path& directory, std::atomic_bool& cancel, int level = 0);
// The files of a map that only this mod can read.
std::vector<fs::path> compressedFiles(const fs::path& directory);
Change expandData(const fs::path& directory, std::atomic_bool& cancel);

// Deletes the only local copy of the audio, keeping a preview of it. The caller
// must have confirmed that the server offers exactly `verifiedHash`.
Change removeSong(const fs::path& directory, const std::string& verifiedHash, std::atomic_bool& cancel);
}
