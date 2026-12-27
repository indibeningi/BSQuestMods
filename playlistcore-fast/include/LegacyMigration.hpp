#pragma once
#include <algorithm>
#include <cerrno>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifdef __linux__
#include <fcntl.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace PlaylistCore::Legacy {
// A migration must never replace an existing playlist, including a racing import.
inline bool RenameNoReplace(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& ec) {
#if defined(__linux__) && defined(SYS_renameat2)
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), 1 /* RENAME_NOREPLACE */) == 0) {
        ec.clear(); return true;
    }
    ec = std::error_code(errno, std::generic_category());
#elif defined(_WIN32)
    if (::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) { ec.clear(); return true; }
    ec = std::error_code(::GetLastError(), std::system_category());
#else
    ec = std::make_error_code(std::errc::operation_not_supported);
#endif
    // Unsupported filesystems keep the original name; it is still loadable.
    return false;
}
struct ScanResult {
    std::vector<std::filesystem::path> files;
    size_t migrated = 0, issues = 0;
};
inline std::string MigratedName(std::string name) {
    constexpr std::string_view suffix = "_BMBF.json";
    while (name.ends_with(suffix)) name.resize(name.size() - suffix.size());
    if (name.empty() || name == "." || name == "..") return {};
    return name;
}
template<class Report> ScanResult Scan(const std::filesystem::path& directory, Report report) {
    ScanResult result;
    std::error_code ec;
    std::filesystem::directory_iterator it(directory, ec), end;
    if (ec) {
        if (ec != std::errc::no_such_file_or_directory) { ++result.issues; report(directory, ec); }
        return result;
    }
    // One snapshot serves migration and loading. Retry on each refresh so that
    // later imports are discovered; ordinary names never issue a rename syscall.
    while (it != end) {
        auto path = it->path();
        auto status = it->symlink_status(ec);
        if (ec) { ++result.issues; report(path, ec); }
        else if (std::filesystem::is_regular_file(status)) result.files.push_back(path);
        it.increment(ec);
        if (ec) { ++result.issues; report(directory, ec); break; }
    }
    std::sort(result.files.begin(), result.files.end());
    for (auto& path : result.files) {
        auto oldName = path.filename().string();
        if (!oldName.ends_with("_BMBF.json")) continue;
        auto name = MigratedName(oldName);
        if (name.empty()) {
            ++result.issues; report(path, std::make_error_code(std::errc::invalid_argument)); continue;
        }
        auto target = path.parent_path() / name;
        if (RenameNoReplace(path, target, ec)) { path = std::move(target); ++result.migrated; }
        else { ++result.issues; report(path, ec); }
    }
    return result;
}
}
