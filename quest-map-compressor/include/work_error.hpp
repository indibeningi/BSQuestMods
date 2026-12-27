#pragma once
#include <stdexcept>
#include <string>
#include <system_error>
#include "storage.hpp"
namespace qmc {
enum class WorkFailure { space, network, io };
// Nothing is wrong with the map: the same work can succeed later.
class RetryableError : public std::runtime_error {
public:
    WorkFailure reason;
    RetryableError(WorkFailure code, const std::string& message) : std::runtime_error(message), reason(code) {}
};
// Whether trying again later makes sense. A file the map names and does not have
// will not appear by itself.
inline bool isTransient(const std::exception& error) {
    if (dynamic_cast<const RetryableError*>(&error) || dynamic_cast<const storage::WriteError*>(&error)) return true;
    const auto* system = dynamic_cast<const std::system_error*>(&error);
    return system && system->code().value() != 2;  // ENOENT, also on Windows
}
// The answer is larger than the caller asked for.
struct TooLarge : std::runtime_error { using std::runtime_error::runtime_error; };
// BeatSaver does not offer this version, or offers something else.
struct NotPublished : std::runtime_error { using std::runtime_error::runtime_error; };
}
