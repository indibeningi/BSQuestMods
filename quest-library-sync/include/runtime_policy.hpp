#pragma once
#include <algorithm>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace qls {
// Fair circular traversal, stable across process restarts and library additions.
inline std::vector<std::string> mapBatch(std::vector<std::string> hashes, const std::string& after, size_t limit) {
    std::sort(hashes.begin(), hashes.end());
    hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
    if (limit && !hashes.empty()) {
        auto first = std::upper_bound(hashes.begin(), hashes.end(), after);
        std::rotate(hashes.begin(), first, hashes.end());
        if (hashes.size() > limit) hashes.resize(limit);
    }
    return hashes;
}
// Independent cleanup steps: persistence/Unity/playlist exceptions must never
// skip release of this mod's Play block. Never call until the worker has joined.
inline std::string finishMaintenance(const std::vector<std::function<void()>>& steps) {
    std::string errors;
    for (const auto& step : steps) try { step(); }
    catch (const std::exception& e) { if (!errors.empty()) errors += " | "; errors += e.what(); }
    catch (...) { if (!errors.empty()) errors += " | "; errors += "Unexpected error"; }
    return errors;
}
// Old pending jobs are informational. Only a durable transaction requires recovery.
inline bool needsStartupRecovery(bool /*pending*/, bool journalExists) { return journalExists; }
}
