#include "background_schedule.hpp"
#include "compressor.hpp"
#include <future>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace std::chrono_literals;
using Schedule = qmc::BackgroundSchedule;
using Scene = qmc::ForegroundScene;
using Mode = qmc::BackgroundMode;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void apply(Mode mode) {
    qmc::setBackgroundPaused(mode == Mode::paused);
    qmc::setBackgroundGameplay(mode == Mode::gameplay);
}
struct Worker {
    std::atomic_bool cancelled{false};
    std::promise<void> entered;
    std::future<void> future;
    Worker() : future(std::async(std::launch::async, [this] {
        entered.set_value();
        qmc::backgroundCheckpoint(cancelled);
    })) {
        check(entered.get_future().wait_for(1s) == std::future_status::ready, "Checkpoint worker did not start");
    }
    ~Worker() {
        cancelled = true;
        qmc::setBackgroundPaused(false);
        qmc::setBackgroundGameplay(false);
        qmc::cancelAudioLoads();
        if (future.valid()) { try { future.get(); } catch (...) {} }
    }
    void blocked(const char* message) { check(future.wait_for(40ms) == std::future_status::timeout, message); }
    void completed(const char* message) {
        check(future.wait_for(1s) == std::future_status::ready, message);
        future.get();
    }
};
void classifier() {
    check(qmc::classifyForegroundScenes({}) == Scene::unknown, "An empty foreground group became eligible");
    for (const auto& name : {"MenuCore", "MainMenu", "MenuViewControllers"})
        check(qmc::classifyForegroundScenes({name}) == Scene::menu, "An active menu group was not recognized");
    check(qmc::classifyForegroundScenes({"MenuCore", "MenuViewControllers", "Environment"}) == Scene::menu,
          "Menu group was not recognized without its root view activation event");
    for (const auto& name : {"GameCore", "StandardGameplay", "MultiplayerGameplayCore"})
        check(qmc::classifyForegroundScenes({name}) == Scene::gameplay, "An active gameplay group was not recognized");
    check(qmc::classifyForegroundScenes({"MenuCore", "GameCore"}) == Scene::gameplay,
          "Menu scene incorrectly overrode active gameplay");
    check(qmc::classifyForegroundScenes({"MenuCore", "StandardGameplay"}) == Scene::gameplay,
          "A menu group containing gameplay was allowed menu throughput");
    check(qmc::classifyForegroundScenes({"Boot", "Environment"}) == Scene::unknown,
          "Unrecognized foreground scenes became eligible");
}
void stateMachine() {
    const Schedule::Time start{};
    Schedule policy;
    check(policy.mode(start, true) == Mode::paused, "Unknown startup state was not paused");
    policy.observeScene(Scene::gameplay, start);
    check(policy.mode(start, true) == Mode::paused, "Gameplay began before SongStarted");
    policy.songStarted();
    check(policy.mode(start, true) == Mode::gameplay, "Started gameplay did not permit budgeted compression");
    check(policy.mode(start, false) == Mode::paused, "Disabled gameplay compression still ran");
    check(policy.mode(start, true, true) == Mode::paused, "Restoration ran during gameplay");

    // The concrete bug: returning from gameplay must resume from the completed
    // foreground MenuCore group even when MainMenuViewController never activates.
    const auto menuToken = policy.beginTransition();
    check(policy.waitingForTransition() && policy.mode(start, true) == Mode::paused, "Transition did not pause work");
    policy.observeScene(Scene::menu, start + 1s);
    check(policy.waitingForTransition() && !policy.menuReady(start + 100s),
          "A foreground observation prematurely completed an active transition");
    check(policy.finishTransition(menuToken, Scene::menu, start + 2s), "Current menu transition was not accepted");
    check(!policy.waitingForTransition() && !policy.menuReady(start + 11s), "Menu settling delay was skipped");
    policy.observeScene(Scene::menu, start + 5s);
    policy.observeScene(Scene::menu, start + 11s);
    check(policy.menuReady(start + 12s) && policy.mode(start + 12s, false, true) == Mode::menu,
          "Repeated scene observations extended the menu cooldown or prevented restoration");
    check(!policy.finishTransition(menuToken, Scene::gameplay, start + 20s), "A duplicate finish callback changed settled state");
    check(policy.mode(start + 20s, true) == Mode::menu, "Duplicate finish changed menu eligibility");
    policy.observeScene(Scene::gameplay, start + 20s);
    check(policy.mode(start + 20s, true) == Mode::paused, "Returning to menu failed to clear the old song permission");

    const auto stale = policy.beginTransition();
    const auto current = policy.beginTransition();
    check(current > stale && !policy.finishTransition(stale, Scene::menu, start + 30s), "A stale callback completed a newer transition");
    policy.songStarted();
    check(policy.mode(start + 30s, true) == Mode::paused && policy.waitingForTransition(),
          "Early SongStarted lifted the transition gate");
    check(policy.finishTransition(current, Scene::gameplay, start + 31s), "Current gameplay transition was not accepted");
    check(policy.mode(start + 31s, true) == Mode::gameplay, "SongStarted before finish was forgotten");
    const auto resetToken = policy.beginTransition();
    policy.songStarted();
    policy.reset();
    check(policy.epoch() > resetToken && !policy.finishTransition(resetToken, Scene::gameplay, start + 40s), "Reset did not invalidate callbacks");
    check(!policy.waitingForTransition() && policy.mode(start + 100s, true) == Mode::paused,
          "Reset retained eligibility or an old song permission");
    policy.observeScene(Scene::gameplay, start + 100s);
    check(policy.mode(start + 100s, true) == Mode::paused, "Reset retained SongStarted permission");
}
void workerGate() {
    const Schedule::Time start{};
    Schedule policy;
    policy.observeScene(Scene::gameplay, start); policy.songStarted();
    const auto transition = policy.beginTransition(); apply(policy.mode(start, true));
    {
        Worker worker;
        worker.blocked("Actual compressor checkpoint ran while a scene transition was pending");
        policy.finishTransition(transition, Scene::menu, start + 1s);
        apply(policy.mode(start + 10s, true));
        worker.blocked("Actual compressor checkpoint skipped menu cooldown");
        policy.observeScene(Scene::menu, start + 5s);
        apply(policy.mode(start + 11s, true));
        worker.completed("Actual compressor checkpoint failed to resume after return to MenuCore");
    }
    const auto next = policy.beginTransition(); apply(policy.mode(start + 20s, true));
    auto audio = qmc::holdAudioLoad();
    {
        Worker worker;
        policy.finishTransition(next, Scene::menu, start + 21s);
        apply(policy.mode(start + 31s, true));
        worker.blocked("Scene policy bypassed a still-active audio load lease");
        audio.reset();
        worker.completed("Worker did not resume after the final audio lease was released");
    }
    qmc::setBackgroundPaused(false); qmc::setBackgroundGameplay(false);
}
}
int main() {
    try {
        classifier(); stateMachine(); workerGate();
        std::cout << "Background schedule tests passed: foreground groups, gameplay-to-menu cooldown, repeated observations, stale/reset callbacks, early SongStarted, restore/gameplay exclusions, actual checkpoint resume and audio lease exclusion\n";
        return 0;
    } catch (const std::exception& error) {
        qmc::setBackgroundPaused(false); qmc::setBackgroundGameplay(false); qmc::cancelAudioLoads();
        std::cerr << error.what() << '\n'; return 1;
    }
}
