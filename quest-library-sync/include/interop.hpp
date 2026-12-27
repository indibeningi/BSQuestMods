#pragma once
#include "sync.hpp"

namespace qls {
// QMC schema 2 keeps the authoritative automatic preference in its job file.
// This is a conservative preflight, not a shared mutex with other managers.
inline bool compressorAllowsMaintenance(const Json& pending, const Json& config) {
    if (!config.is_null() && !config.is_object()) return false;
    bool automatic = config.is_object() ? config.value("auto_compress", false) : false;
    if (!pending.is_null()) {
        if (!pending.is_object()) return false;
        const auto schema = pending.value("schema", 0);
        if (schema != 1 && schema != 2) return false;
        const auto state = pending.value("state", std::string());
        if (state != "completed" && state != "cancelled") return false;
        if (pending.contains("cleanup_roots") && !pending["cleanup_roots"].empty()) return false;
        automatic = pending.value("auto_compress", automatic);
    }
    return !automatic;
}
}
