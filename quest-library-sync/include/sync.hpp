#pragma once
#include "downloads.hpp"
#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace qls {
namespace fs = std::filesystem;
using Json = nlohmann::json;
struct HttpError : std::runtime_error {
    int status;
    HttpError(int code, const std::string& message) : std::runtime_error(message), status(code) {}
};
// Retrying cannot help: the item is reported and left as it is.
struct PermanentError : std::runtime_error { using std::runtime_error::runtime_error; };
// Nothing is reachable, so no item is to blame.
struct OfflineError : std::runtime_error { using std::runtime_error::runtime_error; };
// Not now, and trying again right away is pointless: there is no room for the map
// (space), or too many replaced revisions wait for the next start to be deleted.
struct Postponed : std::runtime_error {
    bool space;
    std::string installed; // hash of the older revision that stays in use meanwhile
    Postponed(bool noSpace, const std::string& message) : std::runtime_error(message), space(noSpace) {}
};
enum class Failure { retry, permanent, offline, space, restart };
struct Options {
    fs::path state;
    std::vector<fs::path> roots;
    std::vector<fs::path> playlistRoots;
    // Always left free; the same margin Quest Map Compressor keeps.
    uint64_t reserveBytes = 128ULL * 1024 * 1024;
    // Replaced revisions that may wait for the next start before updates stop.
    uint64_t retireBytes = 256ULL * 1024 * 1024;
    // Largest ZIP kept in memory, and the most that is downloaded ahead.
    uint64_t memoryBytes = 48ULL * 1024 * 1024;
    size_t ahead = 4; // ZIPs downloaded ahead; zero = none
    bool verifyOnly = false;
    // Playlists: go on to the installed maps, and retire what a playlist replaces.
    bool replaces = false;
    // Safe point between units of work; the runtime blocks here during a song.
    std::function<void()> pause;
    std::function<uint64_t(const fs::path&)> freeSpace; // tests simulate a full disk
    std::function<void(const std::string& hash, long long stageMs, long long commitMs)> installed;
    std::function<void(const std::vector<fs::path>&, const std::vector<std::string>&)> inventory;
    std::function<bool(bool, const std::string&)> includeItem;
    std::function<void(bool, const std::string&)> itemDone;
    std::function<void(bool, const std::string&, const std::string&, Failure)> itemFailed;
    size_t mapLimit = 0; // zero = whole library; daemon persists last attempted hash
    std::string afterHash;
    std::function<void(const std::string&)> checkedHash;
    // Runs before every durable mutation.
    std::function<void()> beforeMutation;
    // Tests can fail after any durable transaction boundary.
    std::function<void(const std::string&)> boundary;
};
struct Map { fs::path path; std::string hash; };
std::string lower(std::string value);
bool validHash(const std::string& value);
std::string readText(const fs::path& path, uint64_t limit = 32ULL * 1024 * 1024);
// Refuses absurd nesting, which would overflow the stack when copied or written.
Json parseJson(const std::string& text);
uint64_t freeSpace(const Options& options, const fs::path& path);
// Quest Map Compressor can store map data with Zstandard. Hashes are defined
// over the original bytes, which this reader (provided by that mod) returns.
using CompressedMapReader = std::optional<std::string> (*)(const fs::path&);
void setCompressedMapReader(CompressedMapReader reader);
// files, when given, receives every name whose content the result depends on.
std::string mapHash(const fs::path& directory, std::vector<std::string>* files = nullptr);
std::string treeHash(const fs::path& directory);
// Info.dat is readable and every file it names is there.
bool generatedFile(const fs::path& file);
bool completeMap(const fs::path& directory);
// Returns the treeHash of the extracted directory, computed while writing it.
// PermanentError: the archive itself is wrong. Postponed: it does not fit.
std::string extractMap(const Payload& zip, const fs::path& output, const std::string& expected,
                       uint64_t available, std::atomic_bool& cancel);
std::string syncUrl(const Json& playlist);
Json updatedPlaylist(const Json& before, const Json& remote, const std::string& source);
Json publishedVersion(const Json& map);
bool permittedUrl(const std::string& url);

// A native crash cannot be caught, and tasks resume by themselves. What is being
// handled is noted on disk, so something the game never came back from `limit`
// times is left alone instead of closing the game at every start.
class CrashGuard {
public:
    static constexpr int limit = 3;
    explicit CrashGuard(const fs::path& state) : file_(state / "crash-guard.json") {}
    int attempts(const std::string& key) const;
    bool blocked(const std::string& key) const { return attempts(key) >= limit; }
    void enter(const std::string& key) const noexcept;
    void leave(const std::string& key) const noexcept;
    void forget() const noexcept; // asked again by hand: everything gets another chance
private:
    Json load() const;
    void save(const Json& value) const noexcept;
    fs::path file_;
};

// Finishes the interrupted transaction, or drops it when that is impossible.
// Every step leaves whole maps and playlists, so dropping it loses no content.
void recover(const Options& options);
// Leftovers of interrupted runs and of older versions, recognised by name.
bool leftovers(const Options& options);
void sweep(const Options& options);
// Deletes the queued old revisions. Only before songs load.
size_t applyRetirements(const fs::path& state);
Json run(const Options& options, bool playlists, std::atomic_bool& cancel,
         const Download& download, const std::function<void(std::string)>& progress);
// These use the same journal/recovery machinery as the production worker.
void commit(const Options& options, const Json& transaction);
Json playlistEdit(const fs::path& file, const Json& before, const Json& after);
}
