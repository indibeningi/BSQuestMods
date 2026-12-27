#ifndef QMC_DEVICE_VALIDATION
#error The menu validation driver must never be compiled into a distribution mod
#endif
#include "compressor.hpp"
#include "storage.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "paper2_scotland2/shared/logger.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Time.hpp"
#include "UnityEngine/UI/Button.hpp"
#include "UnityEngine/Events/UnityEvent.hpp"
#include "TMPro/TMP_Text.hpp"
#include "GlobalNamespace/PauseController.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <vector>

namespace qmc::quest {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr auto logger = Paper::ConstLoggerContext("QuestMapCompressor_MenuValidation");
const fs::path directory = "/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressor";
const fs::path enableFile = directory / "menu-driver-enable";
const fs::path requestFile = directory / "menu-driver-request.json";
const fs::path resultFile = directory / "menu-driver-result.json";
std::atomic_bool started{false};
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string utf8(StringW value) { return value ? static_cast<std::string>(value) : std::string{}; }
bool regularFile(const fs::path& path) {
    struct stat info{};
    return ::lstat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode);
}
struct State {
    std::atomic_bool active{true}, inFlight{false};
    std::mutex resultMutex;
    std::optional<Json> result;
    // These fields are touched only by main-thread callbacks, never the timer.
    bool scaleTouched = false;
    float originalScale = 1.f;
};
void restoreScale(const std::shared_ptr<State>& state) {
    if (!state->scaleTouched) return;
    UnityEngine::Time::set_timeScale(state->originalScale);
    state->scaleTouched = false;
}
struct ButtonRecord {
    UnityEngine::UI::Button* button{};
    std::string name;
    std::string path;
    std::vector<std::string> labels;
};
std::vector<ButtonRecord> activeButtons() {
    std::vector<ButtonRecord> records;
    for (auto* button : UnityEngine::Object::FindObjectsOfType<UnityEngine::UI::Button*>()) {
        if (!button || !button->get_isActiveAndEnabled() || !button->get_gameObject()->get_activeInHierarchy() ||
            !button->get_interactable() || !button->IsInteractable()) continue;
        ButtonRecord record{button, utf8(button->get_gameObject()->get_name()), {}, {}};
        auto node = button->get_transform();
        for (int depth = 0; node && depth < 64; ++depth) {
            record.path = "/" + utf8(node->get_gameObject()->get_name()) + record.path;
            node = node->get_parent();
        }
        for (auto* text : button->GetComponentsInChildren<TMPro::TMP_Text*>(true)) {
            if (!text) continue;
            const auto label = utf8(text->get_text());
            if (!label.empty() && std::find(record.labels.begin(), record.labels.end(), label) == record.labels.end())
                record.labels.push_back(label);
        }
        records.push_back(std::move(record));
    }
    return records;
}
Json snapshot() {
    Json buttons = Json::array();
    for (const auto& record : activeButtons())
        buttons.push_back({{"button_name", record.name}, {"button_path", record.path}, {"labels", record.labels}});
    return {{"buttons", std::move(buttons)}, {"time_scale", UnityEngine::Time::get_timeScale()},
            {"background_paused", backgroundPaused()}, {"background_gameplay", backgroundGameplay()},
            {"active_audio_loads", activeAudioLoads()}};
}
GlobalNamespace::PauseController* pauseController() {
    std::vector<GlobalNamespace::PauseController*> active;
    for (auto* controller : UnityEngine::Object::FindObjectsOfType<GlobalNamespace::PauseController*>())
        if (controller && controller->get_isActiveAndEnabled() && controller->get_gameObject()->get_activeInHierarchy())
            active.push_back(controller);
    require(active.size() == 1, "Expected exactly one active PauseController");
    return active.front();
}
Json execute(const Json& request, const std::shared_ptr<State>& state) {
    const auto command = request.contains("command") ? request.at("command").get<std::string>() : request.at("cmd").get<std::string>();
    if (command == "snapshot") return snapshot();
    if (command == "click") {
        const bool byName = request.contains("button_name"), byLabel = request.contains("label"), byPath = request.contains("button_path");
        require(int(byName) + int(byLabel) + int(byPath) == 1, "Click requires exactly one selector");
        const auto selector = request.at(byName ? "button_name" : byPath ? "button_path" : "label").get<std::string>();
        require(!selector.empty(), "Click selector cannot be empty");
        std::vector<ButtonRecord> matches;
        for (auto& record : activeButtons()) {
            const bool match = byName ? record.name == selector : byPath ? record.path == selector :
                std::find(record.labels.begin(), record.labels.end(), selector) != record.labels.end();
            if (match) matches.push_back(std::move(record));
        }
        require(matches.size() == 1, "Exact click selector must match one active, interactable button");
        // Capture strings before invoking: clicking can destroy the whole view.
        Json clicked{{"button_name", matches.front().name}, {"button_path", matches.front().path}, {"labels", matches.front().labels}};
        auto* event = matches.front().button->get_onClick();
        require(event != nullptr, "Selected button has no click event");
        event->Invoke();
        return {{"clicked", std::move(clicked)}, {"time_scale", UnityEngine::Time::get_timeScale()}};
    }
    if (command == "pause" || command == "return_to_menu") {
        auto* controller = pauseController();
        controller->Pause();
        if (command == "return_to_menu") controller->HandlePauseMenuManagerDidPressMenuButton();
        return {{"action", command}, {"time_scale", UnityEngine::Time::get_timeScale()}};
    }
    if (command == "timescale") {
        require(request.at("value").is_number(), "Timescale value must be numeric 0 or 1");
        const auto value = request.at("value").get<double>();
        require(value == 0.0 || value == 1.0, "Only timescale 0 or 1 is permitted");
        if (!state->scaleTouched) { state->originalScale = UnityEngine::Time::get_timeScale(); state->scaleTouched = true; }
        UnityEngine::Time::set_timeScale(static_cast<float>(value));
        return {{"time_scale", UnityEngine::Time::get_timeScale()}};
    }
    throw std::runtime_error("Unknown menu validation command");
}
Json resultFor(const Json& request) {
    Json result{{"driver", "menu-validation"}, {"ok", false}};
    for (const auto* key : {"seq", "id", "command", "cmd"})
        if (request.is_object() && request.contains(key)) result[key] = request.at(key);
    return result;
}
void queue(const Json& request, const std::shared_ptr<State>& state) {
    BSML::MainThreadScheduler::Schedule([request, state] {
        auto result = resultFor(request);
        try {
            require(state->active, "Menu validation driver has stopped");
            result["result"] = execute(request, state); result["ok"] = true;
        } catch (const std::exception& error) { result["error"] = error.what(); }
        catch (...) { result["error"] = "Managed or unknown exception while executing menu validation"; }
        if (!state->active) {
            try { restoreScale(state); } catch (...) {}
        }
        std::lock_guard lock(state->resultMutex);
        state->result = std::move(result);
        // The native timer publishes the result and clears inFlight. Never
        // enqueue another BSML callback from inside this scheduler callback.
    });
}
bool publish(const std::shared_ptr<State>& state) {
    std::optional<Json> result;
    { std::lock_guard lock(state->resultMutex); result.swap(state->result); }
    if (!result) return false;
    try { storage::writeJson(resultFile, *result); }
    catch (const std::exception& error) { logger.error("Cannot publish menu validation result: {}", error.what()); }
    state->inFlight = false;
    return true;
}
void timer(const std::shared_ptr<State>& state) {
    configureBackgroundThread();
    const auto deadline = Clock::now() + std::chrono::minutes(15);
    std::set<std::string> seen;
    std::string lastPayload;
    try {
        while (Clock::now() < deadline && regularFile(enableFile)) {
            publish(state);
            if (!state->inFlight && regularFile(requestFile)) {
                try {
                    require(fs::file_size(requestFile) <= 65536, "Menu validation request exceeds 64 KiB");
                    std::ifstream input(requestFile, std::ios::binary);
                    require(bool(input), "Cannot open menu validation request");
                    const std::string payload{std::istreambuf_iterator<char>(input), {}};
                    if (payload != lastPayload) {
                        lastPayload = payload;
                        Json request;
                        try {
                            request = Json::parse(payload);
                            require(request.is_object(), "Menu validation request must be an object");
                            const auto& id = request.contains("id") ? request.at("id") : request.at("seq");
                            require(id.is_string() || id.is_number_integer() || id.is_number_unsigned(), "Request needs a unique string/integer id or seq");
                            const auto key = id.dump();
                            require(!key.empty() && key.size() <= 256, "Request id is too long");
                            if (seen.insert(key).second) {
                                require(seen.size() <= 4096, "Menu validation request limit reached");
                                state->inFlight = true;
                                queue(request, state);
                            }
                        } catch (const std::exception& error) {
                            auto result = resultFor(request); result["error"] = error.what();
                            storage::writeJson(resultFile, result);
                            state->inFlight = false;
                        }
                    }
                } catch (const std::exception& error) { logger.error("Menu validation request failed: {}", error.what()); }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    } catch (const std::exception& error) { logger.error("Menu validation driver stopped: {}", error.what()); }
    catch (...) { logger.error("Menu validation driver stopped after unknown exception"); }
    state->active = false;
    // Give the one already-queued callback a bounded chance to publish. It sees
    // active=false and restores any timescale changed by this temporary driver.
    const auto drain = Clock::now() + std::chrono::seconds(3);
    while (state->inFlight && Clock::now() < drain) {
        publish(state);
        if (state->inFlight) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if (!state->inFlight.exchange(true)) {
        try {
            BSML::MainThreadScheduler::Schedule([state] {
                try { restoreScale(state); } catch (...) {}
                state->inFlight = false;
            });
        } catch (...) { state->inFlight = false; }
    }
    started = false;
    logger.info("Menu validation driver stopped (enable removed or 15-minute limit)");
}
}
bool beginMenuValidationIfRequested() {
    if (!regularFile(enableFile)) return false;
    if (started.exchange(true)) return true;
    try {
        auto state = std::make_shared<State>();
        std::thread([state] { timer(state); }).detach();
        logger.info("Temporary menu validation driver enabled for at most 15 minutes");
        return true;
    } catch (const std::exception& error) {
        started = false;
        logger.error("Cannot start menu validation driver: {}", error.what()); return false;
    }
}
}
