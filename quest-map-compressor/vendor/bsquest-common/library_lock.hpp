#pragma once
#include <filesystem>
#include <memory>

namespace bsquest {
inline constexpr const char* libraryMutationLockPath =
    "/data/user/0/com.beatgames.beatsaber/files/LibraryMaintenance/mutation.lock";

// Shared protocol with Library Sync. Never replace or delete the lock file.
// A separate descriptor is required for every contender, including threads.
// Null means contention; inaccessible/unsupported storage throws and fails closed.
std::shared_ptr<void> tryLibraryMutation(const std::filesystem::path& lockPath);
}
