#include "progress.hpp"
#include <algorithm>

namespace qmc {
namespace {
// How many finished songs the speed is measured over.
constexpr std::size_t window = 20;
bool terminal(Work state) { return state == Work::done || state == Work::kept || state == Work::failed; }
}

void ProgressBoard::begin(std::vector<BoardItem> planned) {
    std::lock_guard lock(mutex);
    items = std::move(planned);
    index.clear();
    completed.clear();
    samples.clear();
    saved = 0;
    total = finishedWork = active = 0;
    running.clear();
    previous.reset();
    for (std::size_t i = 0; i < items.size(); ++i) {
        items[i].weight = std::max(items[i].weight, 1.0);
        total += items[i].weight;
        index.emplace(items[i].key, i);
    }
    open = true;
    ++revision;
}

void ProgressBoard::end() {
    std::lock_guard lock(mutex);
    open = false;
    running.clear();
    ++revision;
}

void ProgressBoard::update(const std::string& key, Work state, double fraction) {
    std::lock_guard lock(mutex);
    const auto found = index.find(key);
    if (found == index.end() || terminal(state) || terminal(items[found->second].state)) return;
    auto& item = items[found->second];
    if (item.state != state) ++revision;
    item.state = state;
    item.fraction = std::clamp(fraction, 0.0, 1.0);
    running.insert(found->second);
}

void ProgressBoard::finish(const std::string& key, Work outcome, std::int64_t bytes, std::string detail) {
    std::lock_guard lock(mutex);
    saved += bytes;
    const auto found = index.find(key);
    if (found == index.end() || terminal(items[found->second].state) || !terminal(outcome)) return;
    auto& item = items[found->second];
    item.state = outcome;
    item.fraction = 1;
    item.detail = std::move(detail);
    finishedWork += item.weight;
    completed.push_back(found->second);
    running.erase(found->second);
    samples.emplace_back(active, finishedWork);
    if (samples.size() > window) samples.pop_front();
    ++revision;
}

void ProgressBoard::tick(Clock::time_point now, bool paused) {
    std::lock_guard lock(mutex);
    if (open && !paused && previous) active += std::chrono::duration<double>(now - *previous).count();
    previous = now;
}

double ProgressBoard::workDone() const {
    auto done = finishedWork;
    for (const auto i : running) done += items[i].weight * items[i].fraction;
    return done;
}

BoardSnapshot ProgressBoard::snapshot(std::size_t maximumRows) const {
    std::lock_guard lock(mutex);
    BoardSnapshot result;
    result.active = open;
    result.total = items.size();
    result.finished = completed.size();
    result.savedBytes = saved;
    result.revision = revision;
    result.fraction = total > 0 ? std::min(1.0, workDone() / total) : 0;
    for (const auto i : completed) {
        if (items[i].state == Work::failed) ++result.failed;
        if (items[i].state == Work::kept) ++result.kept;
    }
    // Speed over the last songs, so a slower stretch (playing a level) shows up.
    if (samples.size() >= 3) {
        const auto seconds = active - samples.front().first;
        const auto work = workDone() - samples.front().second;
        if (seconds >= 5 && work > 0) result.etaSeconds = std::max(0.0, total - workDone()) * seconds / work;
    }
    const auto add = [&](std::size_t i) {
        if (result.rows.size() < maximumRows) result.rows.push_back(items[i]);
        else ++result.hiddenRows;
    };
    result.running = running.size();
    if (!running.empty()) result.current = items[*running.begin()];
    for (const auto i : running) add(i);
    for (std::size_t i = 0; i < items.size(); ++i)
        if (!terminal(items[i].state) && !running.contains(i)) add(i);
    for (auto i = completed.rbegin(); i != completed.rend(); ++i) add(*i);
    return result;
}
}
