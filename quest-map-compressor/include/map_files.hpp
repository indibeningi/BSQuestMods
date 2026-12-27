#pragma once
#include "compressor.hpp"
#include <cstdio>
#include <string_view>

namespace qmc {
// SHA-256 as lower-case hex.
std::string audioFingerprint(const fs::path& path, std::atomic_bool& cancel, bool cooperative = true);
std::string bytesFingerprint(std::span<const std::uint8_t> bytes);

// Ends a failed write with an error that is retried later: a full disk says
// nothing about the map being written.
[[noreturn]] void writeFailed(const fs::path& path);

// A new file whose every write is checked, including the ones the C library
// only does when closing.
class OutputFile {
public:
    explicit OutputFile(fs::path path);
    ~OutputFile();
    OutputFile(const OutputFile&) = delete;
    OutputFile& operator=(const OutputFile&) = delete;
    void write(const void* data, std::size_t size);
    void finish();  // flushes, syncs to storage and closes
private:
    fs::path path;
    std::FILE* file = nullptr;
};

// How every file of a map is replaced: the new version is written beside it,
// synced and renamed over it. Killing the process at any point leaves either
// the old file or the new one, plus at most this temporary. It is known by its
// name, never by its inode: headset storage renumbers files on every boot.
class Temporary {
public:
    explicit Temporary(fs::path destination);
    ~Temporary();
    Temporary(const Temporary&) = delete;
    Temporary& operator=(const Temporary&) = delete;
    const fs::path& path() const { return temporary; }
    void write(const void* data, std::size_t size);
    // The rename waits for audio being loaded. `unchanged` runs right before it
    // and throws if the destination is not what it was.
    void commit(std::atomic_bool& cancel, const std::function<void()>& unchanged = {});
private:
    fs::path destination, temporary;
};
void replaceFile(const fs::path& destination, const void* data, std::size_t size, std::atomic_bool& cancel,
                 const std::function<void()>& unchanged = {});
// The same without waiting for audio being loaded: for what is written while the
// game waits for a song.
void replaceFileNow(const fs::path& destination, const void* data, std::size_t size);

// Whether a file name is one of this mod's unfinished files, from any version.
bool isLeftover(std::string_view name);
// Deletes them from a map folder. Only safe while nothing else works on it.
std::size_t removeLeftovers(const fs::path& directory);
// The same for every map under the roots. Returns what could not be cleaned.
nlohmann::json cleanupLibraryArtifacts(const std::vector<fs::path>& roots, std::atomic_bool& stop);

#ifdef QMC_CRASH_TESTING
namespace test {
using CrashCheckpoint = std::function<void(std::string_view)>;
void setCrashCheckpoint(CrashCheckpoint);
void crashCheckpoint(std::string_view);
}
#define QMC_CHECKPOINT(phase) ::qmc::test::crashCheckpoint(phase)
#else
#define QMC_CHECKPOINT(phase) ((void)0)
#endif
}
