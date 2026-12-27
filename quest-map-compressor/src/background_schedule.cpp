#include "background_schedule.hpp"

namespace qmc {
ForegroundScene classifyForegroundScenes(const std::vector<std::string>& foregroundGroup) {
    bool menu = false;
    for (const auto& scene : foregroundGroup) {
        if (scene == "GameCore" || scene.find("Gameplay") != std::string::npos)
            return ForegroundScene::gameplay;
        if (scene == "MenuCore" || scene == "MainMenu" || scene == "MenuViewControllers")
            menu = true;
    }
    return menu ? ForegroundScene::menu : ForegroundScene::unknown;
}
std::uint64_t BackgroundSchedule::beginTransition() {
    ++epoch_;
    awaiting_ = true;
    foreground_ = ForegroundScene::unknown;
    songStarted_ = false;
    menuReadyAt_ = {};
    return epoch_;
}
bool BackgroundSchedule::finishTransition(std::uint64_t token, ForegroundScene scene, Time now) {
    if (!awaiting_ || token != epoch_) return false;
    awaiting_ = false;
    observeScene(scene, now);
    return true;
}
void BackgroundSchedule::observeScene(ForegroundScene scene, Time now) {
    // The still-visible previous group is not evidence that a transition ended.
    if (awaiting_ || foreground_ == scene) return;
    foreground_ = scene;
    if (scene == ForegroundScene::menu) {
        songStarted_ = false;
        menuReadyAt_ = now + std::chrono::seconds(10);
    }
}
void BackgroundSchedule::songStarted() {
    // A song-start callback can precede the transition-finished callback. Keep
    // this permission without lifting the transition gate itself.
    songStarted_ = true;
}
void BackgroundSchedule::reset() {
    ++epoch_;
    awaiting_ = false;
    foreground_ = ForegroundScene::unknown;
    songStarted_ = false;
    menuReadyAt_ = {};
}
std::uint64_t BackgroundSchedule::epoch() const { return epoch_; }
bool BackgroundSchedule::waitingForTransition() const { return awaiting_; }
bool BackgroundSchedule::menuReady(Time now) const {
    return !awaiting_ && foreground_ == ForegroundScene::menu && now >= menuReadyAt_;
}
BackgroundMode BackgroundSchedule::mode(Time now, bool compressDuringGameplay, bool restoring) const {
    if (awaiting_) return BackgroundMode::paused;
    if (menuReady(now)) return BackgroundMode::menu;
    if (foreground_ == ForegroundScene::gameplay && songStarted_ && compressDuringGameplay && !restoring)
        return BackgroundMode::gameplay;
    return BackgroundMode::paused;
}
}
