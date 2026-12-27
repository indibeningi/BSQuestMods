#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace qmc {
enum class ForegroundScene { unknown, menu, gameplay };
enum class BackgroundMode { paused, menu, gameplay };
// Pass only the active (topmost) GameScenesManager group. Loaded additive
// scenes from older groups must never be mixed into this classification.
ForegroundScene classifyForegroundScenes(const std::vector<std::string>& foregroundGroup);

// Main-thread policy; the worker observes the resulting mode through the
// synchronized audio-access gate. Scene observations never finish a transition.
class BackgroundSchedule {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    std::uint64_t beginTransition();
    bool finishTransition(std::uint64_t token, ForegroundScene, Time now);
    void observeScene(ForegroundScene, Time now);
    void songStarted();
    void reset();
    std::uint64_t epoch() const;
    bool waitingForTransition() const;
    bool menuReady(Time now) const;
    BackgroundMode mode(Time now, bool compressDuringGameplay, bool restoring = false) const;
private:
    std::uint64_t epoch_ = 0;
    ForegroundScene foreground_ = ForegroundScene::unknown;
    Time menuReadyAt_{};
    bool awaiting_ = false;
    bool songStarted_ = false;
};
}
