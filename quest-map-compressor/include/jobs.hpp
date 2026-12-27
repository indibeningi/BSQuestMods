#pragma once
#include "compressor.hpp"
#include <mutex>
#include <optional>

namespace qmc {
struct PendingJob {
    std::string id;
    Options options;
    std::vector<fs::path> roots;
    std::string operation = "compression";
    unsigned attempts = 0;
    std::int64_t retryAfter = 0; // Unix seconds; durable backoff across restarts.
};
// Pending requests survive process death. A terminal tombstone is written rather
// than deleting state, so cancellation is durable before the worker is stopped.
class JobStore {
public:
    using Writer = std::function<void(const fs::path&, const nlohmann::json&)>;
    explicit JobStore(fs::path file, Writer writer = {});
    std::optional<PendingJob> load();
    PendingJob save(PendingJob job);
    void cancel();
    void cancelAndDisableAuto(const fs::path& configFile, nlohmann::json config);
    void complete(const std::string& id);
    bool autoEnabled(bool legacyValue);
    void setAuto(bool enabled);
    void defer(const std::string& id);
    std::vector<fs::path> cleanupRoots();
    void cleanupComplete();
private:
    fs::path file;
    Writer writer;
    std::mutex mutex;
    nlohmann::json read();
};
}
