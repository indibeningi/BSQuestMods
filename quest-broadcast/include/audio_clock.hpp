#pragma once
// Timestamps each audio block by counting samples. The audio clock and the headset's
// do not run at exactly the same rate: the difference is corrected little by little, without jumps.
#include <cstdint>

namespace broadcast {

class AudioClock {
    static constexpr std::int64_t jumpNs = 200'000'000;
    int rate_;
    std::int64_t next_ = 0;
    bool started_ = false;

public:
    explicit AudioClock(int rate) : rate_(rate > 0 ? rate : 48000) {}
    // `now`: when the block arrived. Returns the time of its first sample.
    std::int64_t stamp(std::int64_t now, int frames) {
        const auto error = now - next_;
        if (!started_ || error > jumpNs || error < -jumpNs) next_ = now; // Start, pause or dropout.
        else next_ += error / 1000;
        started_ = true;
        const auto result = next_;
        next_ += frames * 1'000'000'000LL / rate_;
        return result;
    }
};

}
