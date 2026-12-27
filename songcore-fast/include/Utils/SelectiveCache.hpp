#pragma once
#include <optional>
#include <string>

namespace SongCore::Utils {
struct SelectiveCacheRecord {
    int directoryHash = 0;
    std::optional<std::string> sha1;
    std::optional<float> songDuration;
    std::optional<std::string> identityFingerprint, durationFingerprint;
    std::optional<std::string> catalogInfoFingerprint;
    bool operator==(const SelectiveCacheRecord&) const = default;
};
// Missing dependencies never authorize reuse. Legacy entries migrate without
// recomputing canonical hashes only when their old validation still succeeds.
inline void ReconcileCache(SelectiveCacheRecord& value, int directoryHash,
    bool selective, const std::optional<std::string>& identity, const std::optional<std::string>& duration,
    bool legacyCoversIdentity = true, bool legacyCoversDuration = true) {
    bool sameLegacy = value.directoryHash == directoryHash;
    if (selective) {
        if (!identity || (value.identityFingerprint ? value.identityFingerprint != identity : !sameLegacy || !legacyCoversIdentity)) value.sha1.reset();
        if (!duration || (value.durationFingerprint ? value.durationFingerprint != duration : !sameLegacy || !legacyCoversDuration)) value.songDuration.reset();
        value.identityFingerprint = identity;
        value.durationFingerprint = duration;
    } else if (!sameLegacy) {
        value.sha1.reset(); value.songDuration.reset();
        value.identityFingerprint.reset(); value.durationFingerprint.reset();
    }
    value.directoryHash = directoryHash;
}
}
