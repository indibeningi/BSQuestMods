#pragma once
// Decides which headset frames go into the video. Monotonic times in nanoseconds.
#include <algorithm>
#include <cstdint>

namespace broadcast {

class FramePacer {
    std::int64_t interval_, next_ = 0;
    bool started_ = false;

public:
    explicit FramePacer(int fps) : interval_(1'000'000'000LL / std::max(fps, 1)) {}

    // The half-frame margin of the headset makes 90 Hz -> 30 fps take
    // exactly one out of three. After a stall it does not try to catch up.
    bool take(std::int64_t now, std::int64_t displayPeriod) {
        if (started_ && now + displayPeriod / 2 < next_) return false;
        next_ = !started_ || now - next_ > interval_ / 2 ? now + interval_ : next_ + interval_;
        started_ = true;
        return true;
    }
};

}
