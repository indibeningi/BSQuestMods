#pragma once

// Decides whether the game is really missing frames. A single hitch (loading the song, a system notice) does not
// count.
class FrameGuard {
    static constexpr float settle = 3, window = 1, stall = 0.2f; // Seconds.
    static constexpr float enough = 0.96f;
    float warm_ = 0, time_ = 0;
    int frames_ = 0, bad_ = 0;

public:
    void reset() { *this = {}; }
    // Once per frame. "true": two windows in a row below what the display asks for.
    bool slow(float seconds, float wanted) {
        if (seconds > stall) { reset(); return false; } // That is a load: wait again until it settles.
        if (warm_ < settle) { warm_ += seconds; return false; }
        time_ += seconds;
        ++frames_;
        if (time_ < window) return false;
        const float reached = static_cast<float>(frames_) / time_;
        time_ = 0;
        frames_ = 0;
        bad_ = wanted >= 60 && reached <= wanted * enough ? bad_ + 1 : 0;
        return bad_ >= 2;
    }
};
