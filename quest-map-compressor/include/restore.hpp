#pragma once
#include "compressor.hpp"
#include <map>
#include <span>

namespace qmc {
// SongCore's hash is Info.dat + referenced beatmap data (and V4 audio/lightshow
// data), never the musical audio. Names and bytes remain unchanged.
std::string mapHash(const fs::path& directory, std::atomic_bool* cancel = nullptr);
// Beatmap, lightshow and audio-data files named by Info.dat (not Info.dat itself).
std::vector<fs::path> mapDataFiles(const fs::path& directory);
// The song inside a BeatSaver ZIP, only if the ZIP is exactly version `hash`.
std::vector<std::uint8_t> songFromZip(std::span<const std::uint8_t> zip, const std::string& hash,
                                      std::size_t maximumBytes = 256ULL * 1024 * 1024);
// Several files of that ZIP; the ones it does not have are left out.
std::map<std::string, std::vector<std::uint8_t>> filesFromZip(std::span<const std::uint8_t> zip, const std::string& hash,
                                                             const std::vector<std::string>& names, std::atomic_bool& cancel,
                                                             std::size_t maximumBytes = 256ULL * 1024 * 1024);
// The file of any ZIP that has exactly these contents; empty when none does.
std::vector<std::uint8_t> matchingFile(std::span<const std::uint8_t> zip, std::uintmax_t size, const std::string& sha256,
                                       std::atomic_bool& cancel);
// Notes what an untouched song was, so that it can be recognised when it is
// downloaded again. The second form is for one that was never on disk.
void recordOriginalAudio(const fs::path& directory, const fs::path& audio,
                         std::uintmax_t originalBytes, std::atomic_bool* cancel = nullptr,
                         const std::string& knownFingerprint = {});
void recordOriginalAudio(const fs::path& directory, const std::string& name, const AudioInfo& info,
                         std::span<const std::uint8_t> original, std::atomic_bool* cancel = nullptr);

// Everything noted: {"map_hash", "files": {name: record}}; null when nothing was.
nlohmann::json originalNotes(const fs::path& directory);
// What was noted about the untouched file `name`; null when nothing was.
// Throws if the map changed since.
nlohmann::json originalRecord(const fs::path& directory, const std::string& name, std::atomic_bool* cancel = nullptr);
// Drops that note once the untouched file is back.
void forgetOriginalAudio(const fs::path& directory, const std::string& name);

namespace virtualmap { using Fetch = std::function<std::vector<std::uint8_t>(const std::string&, std::size_t, std::atomic_bool&)>; }
namespace quest {
virtualmap::Fetch memoryDownload(bool background);
}
}
