#pragma once
#include <algorithm>

// How much the mod's own camera draws. If the game misses frames it gets lighter, always with the same view.
struct CameraEffort {
    int fps;
    float scale; // Of the video size, per side.
    int samples; // Antialiasing.
    static constexpr int lightest = 2;
    static CameraEffort of(int step, int fps) {
        return step <= 0 ? CameraEffort{fps, 1, 4} : CameraEffort{std::min(fps, 30), step == 1 ? 1.f : 2.f / 3, step == 1 ? 4 : 1};
    }
    // At 30 fps the first step would change nothing.
    static int lighter(int step, int fps) { return std::min(fps <= 30 ? lightest : step + 1, lightest); }
};

// Decides whether the game is really missing frames. A single hitch (loading the song, a system notice) does not count.
class FrameGuard {
    static constexpr float settle = 3, window = 1, stall = 0.2f; // Seconds.
    static constexpr float enough = 0.96f;
    float warm_ = 0, time_ = 0;
    int frames_ = 0, bad_ = 0;

public:
    void reset() { *this = {}; }
    // Once per frame. "true": three windows in a row below what the display asks for.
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
        return bad_ >= 3;
    }
};
