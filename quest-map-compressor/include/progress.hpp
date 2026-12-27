#pragma once
#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace qmc {
enum class Work { pending, downloading, encoding, compressing, restoring, done, kept, failed };

struct BoardItem {
    std::string key;    // map folder
    std::string name;
    double weight = 1;  // seconds of audio to encode; drives bar and ETA
    Work state = Work::pending;
    double fraction = 0;
    std::string detail;
};

struct BoardSnapshot {
    bool active = false;
    std::size_t total = 0, finished = 0, failed = 0, kept = 0;
    std::int64_t savedBytes = 0;
    double fraction = 0;               // 0..1, weighted
    std::optional<double> etaSeconds;  // empty until there is something to measure
    std::optional<BoardItem> current;
    std::size_t running = 0;           // maps being worked on, `current` included
    std::vector<BoardItem> rows;       // running, then waiting, then finished (newest first)
    std::size_t hiddenRows = 0;
    std::uint64_t revision = 0;        // changes when rows do (not with fraction)
};

// What a pass still has to do, shared between the worker and the menu. Only
// maps with real work are listed; the rest never appear.
class ProgressBoard {
public:
    using Clock = std::chrono::steady_clock;
    void begin(std::vector<BoardItem> items);
    void end();
    void update(const std::string& key, Work state, double fraction = 0);
    // Unlisted maps only add to the space freed.
    void finish(const std::string& key, Work outcome, std::int64_t savedBytes, std::string detail = {});
    // Call regularly. Time spent paused does not count towards the estimate.
    void tick(Clock::time_point now, bool paused);
    BoardSnapshot snapshot(std::size_t maximumRows) const;
private:
    double workDone() const;
    mutable std::mutex mutex;
    std::vector<BoardItem> items;
    std::unordered_map<std::string, std::size_t> index;
    std::vector<std::size_t> completed;  // item indices in finishing order
    std::deque<std::pair<double, double>> samples;  // active seconds, work done
    std::int64_t saved = 0;
    double total = 0, finishedWork = 0, active = 0;
    std::set<std::size_t> running;
    std::optional<Clock::time_point> previous;
    std::uint64_t revision = 0;
    bool open = false;
};
}
