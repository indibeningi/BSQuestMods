#include "storage.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <system_error>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace bsquest::storage {
namespace {
namespace fs = std::filesystem;
void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
[[noreturn]] void systemFailure(const char* operation) {
#ifdef _WIN32
    const auto code = static_cast<int>(GetLastError());
    throw std::system_error(code, std::system_category(), operation);
#else
    throw std::system_error(errno, std::generic_category(), operation);
#endif
}
fs::path parent(const fs::path& path) {
    require(!path.empty() && path.has_filename() && path.filename() != "." && path.filename() != "..",
            "Storage path must name a file");
    return fs::canonical(path.parent_path().empty() ? fs::path(".") : path.parent_path());
}
enum class PathKind { missing, regular, other };
PathKind pathKind(const fs::path& path) {
    // Native errno/Win32 values remain valid across separately linked libc++
    // runtimes. Do not classify absence through std::error_category equality.
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES)
        return (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ? PathKind::other : PathKind::regular;
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return PathKind::missing;
    throw std::system_error(static_cast<int>(error), std::system_category(), "Inspect storage path");
#else
    struct stat status{};
    if (::lstat(path.c_str(), &status) == 0) return S_ISREG(status.st_mode) ? PathKind::regular : PathKind::other;
    const auto error = errno;
    if (error == ENOENT || error == ENOTDIR) return PathKind::missing;
    throw std::system_error(error, std::generic_category(), "Inspect storage path");
#endif
}
void regularFile(const fs::path& path) {
    require(pathKind(path) == PathKind::regular,
            "Storage source must be a regular file without a symlink");
}
void destinationFile(const fs::path& path) {
    const auto kind = pathKind(path);
    require(kind == PathKind::missing || kind == PathKind::regular,
            "Storage destination must be a regular file without a symlink");
}
class NativeFile {
#ifdef _WIN32
    HANDLE value = INVALID_HANDLE_VALUE;
#else
    int value = -1;
#endif
public:
    NativeFile() = default;
    NativeFile(const NativeFile&) = delete;
    NativeFile& operator=(const NativeFile&) = delete;
    ~NativeFile() {
#ifdef _WIN32
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
#else
        if (value >= 0) ::close(value);
#endif
    }
    bool createExclusive(const fs::path& path) {
#ifdef _WIN32
        value = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (value == INVALID_HANDLE_VALUE) {
            if (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS) return false;
            systemFailure("Create exclusive storage temporary");
        }
#else
        value = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (value < 0) {
            if (errno == EEXIST) return false;
            systemFailure("Create exclusive storage temporary");
        }
#endif
        return true;
    }
    void openExisting(const fs::path& path) {
#ifdef _WIN32
        value = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (value == INVALID_HANDLE_VALUE) systemFailure("Open storage file for sync");
#else
        value = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (value < 0) systemFailure("Open storage file for sync");
#endif
    }
    void write(const std::string& bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
#ifdef _WIN32
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1U << 30));
            DWORD actual = 0;
            if (!WriteFile(value, bytes.data() + offset, count, &actual, nullptr)) systemFailure("Write storage temporary");
            require(actual != 0, "Storage write made no progress");
#else
            const auto count = std::min<std::size_t>(bytes.size() - offset, 1U << 30);
            const auto actual = ::write(value, bytes.data() + offset, count);
            if (actual < 0) {
                if (errno == EINTR) continue;
                systemFailure("Write storage temporary");
            }
            require(actual != 0, "Storage write made no progress");
#endif
            offset += static_cast<std::size_t>(actual);
        }
    }
    void sync() {
#ifdef _WIN32
        if (!FlushFileBuffers(value)) systemFailure("Flush storage file");
#else
        int result;
        do { result = ::fsync(value); } while (result < 0 && errno == EINTR);
        if (result < 0) systemFailure("Sync storage file");
#endif
    }
    void close() {
#ifdef _WIN32
        const auto handle = value;
        value = INVALID_HANDLE_VALUE;
        if (!CloseHandle(handle)) systemFailure("Close storage file");
#else
        const auto descriptor = value;
        value = -1;
        // Retrying close after EINTR can close an unrelated, reused descriptor.
        if (::close(descriptor) < 0) systemFailure("Close storage file");
#endif
    }
};
struct Temporary {
    fs::path path;
    bool owned = false;
    ~Temporary() {
        if (!owned) return;
        std::error_code error;
        fs::remove(path, error);
    }
};
fs::path uniqueTemporary(const fs::path& directory) {
    static std::atomic_uint64_t serial{0};
#ifdef _WIN32
    const auto process = GetCurrentProcessId();
#else
    const auto process = getpid();
#endif
    return directory / (".qmc-write-" + std::to_string(process) + "-" +
                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                        "-" + std::to_string(++serial) + ".tmp");
}
}

std::string volumeKey(const fs::path& path) {
#ifdef _WIN32
    wchar_t volume[MAX_PATH]{};
    if (!GetVolumePathNameW(fs::absolute(path).c_str(), volume, MAX_PATH)) systemFailure("Find storage volume");
    return fs::path(volume).generic_string();
#else
    struct stat status{};
    if (::stat(path.c_str(), &status) != 0) systemFailure("Find storage device");
    return std::to_string(static_cast<std::uint64_t>(status.st_dev));
#endif
}
void syncFile(const fs::path& path) {
    regularFile(path);
    NativeFile file;
    file.openExisting(path);
    file.sync();
    file.close();
}
bool syncDirectory(const fs::path& path) {
    const auto directory = fs::canonical(path);
    require(fs::is_directory(directory), "Directory sync requires a directory");
#ifdef _WIN32
    // Win32 has no portable, supported equivalent of fsync on a directory.
    // File data is flushed separately and replace uses MOVEFILE_WRITE_THROUGH.
    return false;
#else
    const auto descriptor = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0) systemFailure("Open parent directory for sync");
    int result;
    do { result = ::fsync(descriptor); } while (result < 0 && errno == EINTR);
    const auto error = errno;
    const auto closeResult = ::close(descriptor);
    const auto closeError = errno;
    if (result < 0) {
        if (error == EINVAL || error == ENOTSUP || error == EOPNOTSUPP || error == ENOSYS) {
            if (closeResult < 0) throw std::system_error(closeError, std::generic_category(), "Close parent directory after unsupported sync");
            return false;
        }
        throw std::system_error(error, std::generic_category(), "Sync parent directory");
    }
    if (closeResult < 0) throw std::system_error(closeError, std::generic_category(), "Close synced parent directory");
    return true;
#endif
}
void replace(const fs::path& temporary, const fs::path& destination) {
    require(parent(temporary) == parent(destination), "Atomic replacement requires sibling files");
    regularFile(temporary);
    destinationFile(destination);
    require(pathKind(destination) == PathKind::missing || !fs::equivalent(temporary, destination),
            "Atomic replacement source aliases destination");
#ifdef _WIN32
    // Windows may briefly deny replacement while another handle/rename is
    // completing. Retrying the same atomic operation never exposes a partial
    // destination and does not fall back to copying or deleting the original.
    for (unsigned attempt = 0;; ++attempt) {
        if (MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) break;
        const auto error = GetLastError();
        if (attempt == 49 || (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED)) {
            SetLastError(error);
            systemFailure("Atomic storage replacement");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
#else
    fs::rename(temporary, destination);
#endif
}
bool writeJson(const fs::path& destination, const nlohmann::json& value) {
    bool committed = false;
    try {
        const auto directory = parent(destination);
        destinationFile(destination);
        const auto bytes = value.dump(2) + "\n";
        Temporary temporary;
        NativeFile file;
        bool created = false;
        for (unsigned attempt = 0; attempt < 32 && !created; ++attempt) {
            temporary.path = uniqueTemporary(directory);
            created = file.createExclusive(temporary.path);
        }
        require(created, "Cannot allocate a unique storage temporary");
        temporary.owned = true;
        file.write(bytes);
        file.sync();
        file.close();
        replace(temporary.path, destination);
        committed = true;
        return syncDirectory(directory);
    } catch (const std::exception& error) {
        throw WriteError(error.what(), committed);
    }
}
}
