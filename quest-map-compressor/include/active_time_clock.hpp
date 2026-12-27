#pragma once
#include <chrono>
#include <functional>
#include <mutex>
#include <utility>

namespace qmc {
// Unity lifecycle notifications update this clock on the main thread. Workers
// only read the accumulated active time; no Unity API is called from a worker.
class ActiveTimeClock {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Source = std::function<Time()>;
    explicit ActiveTimeClock(Source source = Clock::now) : source_(std::move(source)), changed_(source_()) {}

    bool setFocused(bool value) { return update(value, true); }
    bool setPaused(bool value) { return update(value, false); }
    Time now() const {
        std::lock_guard lock(mutex_);
        return Time(elapsed_ + (focused_ && !paused_ ? source_() - changed_ : Clock::duration::zero()));
    }
    bool active() const {
        std::lock_guard lock(mutex_);
        return focused_ && !paused_;
    }
private:
    bool update(bool value, bool focus) {
        std::lock_guard lock(mutex_);
        const auto current = source_();
        if (focused_ && !paused_) elapsed_ += current - changed_;
        changed_ = current;
        const bool changed = (focus ? focused_ : paused_) != value;
        if (focus) focused_ = value;
        else paused_ = value;
        return changed;
    }
    Source source_;
    mutable std::mutex mutex_;
    Time changed_;
    Clock::duration elapsed_{};
    // Do not count time before the main-thread lifecycle observer initializes.
    bool focused_ = false, paused_ = false;
};
}
