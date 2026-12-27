#pragma once
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <memory>
#include <span>
#include <nlohmann/json.hpp>

namespace qmc {
namespace fs = std::filesystem;
fs::path songAudioPath(const fs::path& directory);
// The song first, then the separate preview some maps have.
std::vector<fs::path> audioFiles(const fs::path& directory);
inline constexpr int defaultBitrateKbps = 128;
struct Options {
    int bitrateKbps = defaultBitrateKbps;
    double minimumSaving = 0.05;
    bool minifyJson = false; // Changes map hashes: opt-in only.
    bool apply = false;
    std::string codec = "opus";
};
struct AudioInfo {
    int channels{};
    long sampleRate{};
    std::int64_t samples{};
    double seconds{}, bitrateKbps{};
    int previousTarget{};
    std::string codec = "vorbis";
};
struct Map {
    fs::path directory;
    fs::path songAudio;
    std::string name;
    std::vector<fs::path> audio;
    std::vector<fs::path> json;
};
struct OpusTestSample {
    std::string name;
    fs::path source, output;
    AudioInfo originalInfo, opusInfo;
    std::uintmax_t originalBytes{}, opusBytes{};
};
struct ScanError { fs::path directory; std::string message; };
using Progress = std::function<void(const std::string&)>;
// What run() may ask its caller for. Both are optional.
struct RunHooks {
    // The untouched song of this map version, kept in memory. Without it a song
    // that was already compressed is never touched again.
    std::function<std::vector<std::uint8_t>(const fs::path& directory, std::atomic_bool& cancel)> original;
    // Downloading (true) or encoding (false), with the fraction encoded.
    std::function<void(bool downloading, double fraction)> stage;
};
using Fraction = std::function<void(double)>;
// What a pass would do with a song: nothing, encode the untouched original on
// disk, or fetch the original again to apply another bitrate or codec.
enum class SongAction { none, encode, retarget };
struct SongPlan { SongAction action = SongAction::none; const char* reason = ""; std::uintmax_t estimate = 0; };
SongPlan planSong(const AudioInfo& info, std::uintmax_t bytes, const Options& options);
inline constexpr std::size_t opusPcmLimit = 256ULL * 1024 * 1024;
bool opusPlaybackFits(const AudioInfo& info);
// Leases can be released on a different thread from acquisition.
std::shared_ptr<void> holdAudioLoad();
std::shared_ptr<void> holdAudioWrite(std::atomic_bool& cancel);
void cancelAudioLoads();
std::size_t activeAudioLoads();
// Worker-only cooperative gates. Playback and duration lookup never wait here.
void setBackgroundPaused(bool paused);
bool backgroundPaused();
void setBackgroundPowerPaused(bool value);
bool backgroundPowerPaused();
void setBackgroundGameplay(bool gameplay);
// Asked at every checkpoint, from the workers: true makes them wait. It must be
// quick and stay valid until the game closes. nullptr removes it.
void setBackgroundYield(bool (*busy)() noexcept);
bool backgroundGameplay();
// Lowest priority. A `helper` also stands still while a level is played, where
// only one thread may work and only a little.
void configureBackgroundThread(bool helper = false);
void backgroundCheckpoint(std::atomic_bool& cancel);
AudioInfo inspect(const fs::path& file, bool decode = false, std::atomic_bool* backgroundCancel = nullptr);
bool isOpus(const fs::path& file);
AudioInfo inspectOpus(const fs::path& file, bool decode = false, std::atomic_bool* backgroundCancel = nullptr);
void encodeOpus(const fs::path& input, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress = {});
void encodeOpus(std::span<const std::uint8_t> vorbis, const fs::path& output, int kbps, std::atomic_bool& cancel,
                const Fraction& progress = {});
void encodeVorbis(std::span<const std::uint8_t> vorbis, const fs::path& output, int kbps, std::atomic_bool& cancel,
                  const Fraction& progress = {});
// For a song whose original is gone: plays without this mod, sounds the same.
void opusToVorbis(const fs::path& input, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress = {});
// Interleaved float PCM at 48 kHz, bounded before allocation. Used by the game loader.
std::vector<float> decodeOpus(const fs::path& file, std::size_t maximumBytes,
                             const std::function<bool()>& cancelled = {});
// A bounded PCM block at a time. Offset is in interleaved float samples.
void decodeOpusChunks(const fs::path& file, std::size_t maximumBytes,
    const std::function<void(std::vector<float>,std::size_t)>& consume,
    const std::function<bool()>& cancelled = {});
OpusTestSample prepareOpusTest(const fs::path& mapsRoot, const fs::path& output,
                              int bitrate, std::atomic_bool& cancel, Progress progress = {});
std::vector<Map> discover(const fs::path& root, std::vector<ScanError>* errors = nullptr,
                          std::atomic_bool* cancel = nullptr);
std::string minify(const std::string& input);
nlohmann::json run(const fs::path& root, const Options& options,
                   std::atomic_bool& cancel, Progress progress = {}, const RunHooks& hooks = {});
}
