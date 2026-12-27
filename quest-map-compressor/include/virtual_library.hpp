#pragma once
#include "virtual_map.hpp"
#include "progress.hpp"
#include <chrono>
#include <map>
#include <mutex>
#include <span>

namespace qmc::virtualmap {
// HTTPS GET into memory. Returns an empty vector for HTTP 404, throws otherwise
// on failure, and never returns more than `maximum` bytes.
using Fetch = std::function<std::vector<std::uint8_t>(const std::string& url, std::size_t maximum, std::atomic_bool& cancel)>;

inline constexpr std::size_t maximumSongZip = 256ULL * 1024 * 1024;
std::string songZipUrl(const std::string& hash);

struct Published { std::string zipUrl; };
// Which of these version hashes BeatSaver currently offers. Missing = not offered.
// `background` pauses between requests while the game is loading or playing.
std::map<std::string, Published> published(const std::vector<std::string>& hashes, const Fetch& fetch, std::atomic_bool& cancel,
                                          bool background = true);

// The ZIP of one version, kept in memory. Throws NotPublished when BeatSaver no
// longer has it. In the background, unusually large ones go one at a time.
std::vector<std::uint8_t> downloadZip(const std::string& hash, const Fetch& fetch, std::atomic_bool& cancel, bool background);
// The song of one version, taken from its ZIP and checked against the hash.
std::vector<std::uint8_t> downloadSong(const std::string& hash, const Fetch& fetch, std::atomic_bool& cancel,
                                       bool background = false);
// BeatSaver keeps the latest version of a map only, and most updates do not
// touch the song. `record` is what was noted about the original: its SHA-256
// tells the same song in another version. Empty when it cannot be found.
std::vector<std::uint8_t> songFromNewerVersion(const std::string& hash, const nlohmann::json& record, const Fetch& fetch,
                                               std::atomic_bool& cancel);

// Re-encodes a cover image as a smaller JPEG; empty when it cannot.
using CoverEncoder = std::function<std::vector<std::uint8_t>(std::span<const std::uint8_t> image)>;
// A native crash cannot be caught. The maps being worked on are noted on disk:
// the ones noted when the game died are suspects, taken one by one next time so
// that only the guilty one is noted again. After `limit` times it is left alone
// and work that resumes by itself cannot close the game forever.
class CrashGuard {
public:
    static constexpr int limit = 3;
    explicit CrashGuard(fs::path file);
    bool blocked(const fs::path& map) const;
    bool suspect(const fs::path& map) const;
    // Moves the suspects to the front and returns how many there are.
    std::size_t suspectsFirst(std::vector<fs::path>& maps) const;
    void enter(std::span<const fs::path> maps);
    void leave(std::span<const fs::path> maps) noexcept;
    void enter(const fs::path& map) { enter({&map, 1}); }
    void leave(const fs::path& map) noexcept { leave({&map, 1}); }
    void forget() noexcept;  // asked again by hand: every map gets another chance
    // Anything that unwinds, errors and cancelling included, clears the note.
    // Only the process dying leaves it behind.
    class Watch {
        CrashGuard* guard;
        std::span<const fs::path> maps;
    public:
        Watch(CrashGuard* value, std::span<const fs::path> noted) : guard(value), maps(noted) { if (guard) guard->enter(maps); }
        ~Watch() { if (guard) guard->leave(maps); }
        Watch(const Watch&) = delete;
        Watch& operator=(const Watch&) = delete;
    };
private:
    void save() const noexcept;
    mutable std::mutex mutex;
    fs::path file;
    std::map<std::string, int> attempts;  // started and never finished
};
// Whether some map under the roots only loads with this mod's compressed reader.
bool hasConvertedMaps(const std::vector<fs::path>& roots, std::atomic_bool& cancel);
// Where the songs live: recompressed on the headset, or downloaded when played.
enum class Mode { local, streaming };
struct Conversion {
    Mode mode = Mode::streaming;
    CoverEncoder cover;  // none: covers are left as they are
    Options audio;       // local mode: how songs are recompressed
    ProgressBoard* board = nullptr;  // where each map's progress is shown
    // Apply a changed bitrate or codec to songs compressed before, downloading
    // their originals. Only a whole-library pass does this.
    bool retarget = true;
    CrashGuard* guard = nullptr;
    unsigned workers = 1;  // maps converted at the same time by keepConverted()
};
// What converting these folders involves, before anything is touched.
struct Plan {
    std::vector<BoardItem> items;  // only maps with work
    std::size_t encode = 0;        // songs encoded from the file on the headset
    std::size_t download = 0;      // songs whose original is downloaded first
    std::uintmax_t downloadBytes = 0;
    std::int64_t savedBytes = 0;   // estimated; negative: more space used
};
Plan planConversion(const std::vector<fs::path>& folders, const Conversion& conversion, std::atomic_bool& cancel,
                    const Progress& progress = {});
// Every map folder directly under the roots.
std::vector<fs::path> mapFolders(const std::vector<fs::path>& roots, std::atomic_bool& cancel);
// In both modes map data is compressed and large covers become JPEG. Then
// `local` recompresses the songs, downloading back those that were streamed, and
// `streaming` removes those whose exact version the server offers. Safe to
// interrupt and run again.
nlohmann::json convert(const std::vector<fs::path>& roots, const Conversion& conversion, const Fetch& fetch, std::atomic_bool& cancel,
                       Progress progress = {});
// Map folders already handled, with the modification time they had then, so only
// new or changed ones are looked at again. Kept in a file across restarts.
class Ledger {
public:
    explicit Ledger(fs::path file);
    // No readable record yet: keepConverted() then only records what is there.
    bool unknown() const { return !known; }
    // Unrecorded or changed map folders that nothing has written to for `settle`.
    std::vector<fs::path> pending(const std::vector<fs::path>& roots, std::chrono::seconds settle, std::atomic_bool& cancel) const;
    void record(const fs::path& directory);
    // Records every folder as it is: only later additions become pending.
    void baseline(const std::vector<fs::path>& roots, std::atomic_bool& cancel);
    // Forgets everything so the next passes convert the whole library. It stays
    // requested, across restarts, until nothing is left or it is dropped.
    void beginFullPass();
    bool fullPass() const { return full; }
    void endFullPass() { full = false; }
    void save() const;
private:
    fs::path file;
    std::map<std::string, std::int64_t> seen;
    bool known = false, full = false;
};
// convert() for whatever the ledger has not seen, in batches that are
// remembered one by one. Maps still being downloaded wait for a later call.
nlohmann::json keepConverted(const std::vector<fs::path>& roots, Ledger& ledger, const Conversion& conversion, const Fetch& fetch,
                             std::atomic_bool& cancel, Progress progress = {}, std::chrono::seconds settle = std::chrono::seconds(60));
// Used by everything that writes covers or reads what a map shows.
fs::path coverPath(const fs::path& directory);
std::string mapTitle(const fs::path& directory);
}
