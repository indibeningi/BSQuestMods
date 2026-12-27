#pragma once
#include <filesystem>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace bsquest::storage {
// A failure after rename can leave the new JSON committed. Callers must stop
// the operation on either value; a later launch can inspect the actual state.
class WriteError : public std::runtime_error {
    bool renamed_;
public:
    WriteError(const std::string& message, bool renamed)
        : std::runtime_error(message), renamed_(renamed) {}
    bool committed() const noexcept { return renamed_; }
};

void syncFile(const std::filesystem::path& file);
std::string volumeKey(const std::filesystem::path& path);
// Returns false only when directory syncing is unsupported by this filesystem
// or platform. Other open/sync errors throw. File sync + rename still protects
// against a process crash when directory syncing is unavailable.
bool syncDirectory(const std::filesystem::path& directory);
// Same-directory atomic rename only. No checkpoints, file sync, or directory
// sync occur here; callers may hold their short audio replacement lease.
void replace(const std::filesystem::path& siblingTemporary,
             const std::filesystem::path& destination);
// Unique, exclusively-created sibling temporary -> checked write -> file sync
// -> atomic rename -> directory sync. Returns directory-sync support.
bool writeJson(const std::filesystem::path& destination, const nlohmann::json& value);
}
