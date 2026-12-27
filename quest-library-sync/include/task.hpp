#pragma once
#include "sync.hpp"
#include <chrono>
#include <mutex>
#include <memory>

namespace qls {
// One explicit, finite task, stored with atomic durable JSON writes. Item
// checkpoints are written at most every five seconds; after a crash the last few
// items are simply checked again, and maps already installed are found in place.
class Task {
    Options options_;
    mutable std::mutex mutex_;
    Json data_;
    bool dirty_ = false;
    std::chrono::steady_clock::time_point saved_{};
    void save(Json next);
    void checkpoint(bool force = false); // requires mutex_
    void inventory(const std::vector<fs::path>& lists, const std::vector<std::string>& hashes);
public:
    explicit Task(const Options& options);
    static std::shared_ptr<Task> create(const Options& options, const std::string& mode);
    Json snapshot() const;
    bool pending() const;
    size_t doneCount() const;
    std::string lastError() const;
    std::string progressText() const;
    void cancel();
    // Works through every unfinished item, publishing each map as it arrives.
    Json pass(std::atomic_bool& cancel, const Download& network,
              const std::function<void(std::string)>& progress);
};
// Whether there is a task that can continue with these folders.
bool pendingTask(const Options& options);
// Items left for later: reason is "space" or "restart".
size_t postponedItems(const Json& task, const std::string& reason);
std::string describeProgress(const Json& task);
}
