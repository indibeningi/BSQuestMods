#pragma once
#ifndef QLS_DEVICE_VALIDATION
#error Menu automation is diagnostic-only
#endif
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Time.hpp"
#include "UnityEngine/EventSystems/EventSystem.hpp"
#include "UnityEngine/EventSystems/BaseInputModule.hpp"
#include "HMUI/FlowCoordinator.hpp"
#include "TMPro/TMP_Text.hpp"

namespace qls::validation {
struct Button {
    UnityEngine::UI::Button* object;
    Json description;
};
inline std::vector<Button> buttons() {
    std::vector<Button> result;
    for (auto* button : UnityEngine::Object::FindObjectsOfType<UnityEngine::UI::Button*>()) {
        if (!button || !button->get_isActiveAndEnabled() || !button->IsInteractable() ||
            !button->get_interactable() || !button->get_gameObject()->get_activeInHierarchy()) continue;
        Json labels = Json::array();
        for (auto* label : button->GetComponentsInChildren<TMPro::TMP_Text*>(true)) {
            auto text = static_cast<std::string>(label->get_text());
            if (!text.empty()) labels.push_back(text);
        }
        result.push_back({button, {{"name", static_cast<std::string>(button->get_gameObject()->get_name())}, {"labels", labels}}});
    }
    return result;
}
inline Json snapshot() {
    Json result{{"buttons", Json::array()}, {"flows", Json::array()}, {"time_scale", UnityEngine::Time::get_timeScale()}};
    result["play_blockers"] = Json::array();
    for (const auto& reason : SongCore::API::PlayButton::GetPlayButtonDisablingModInfos())
        result["play_blockers"].push_back({{"mod", reason.modID}, {"reason", reason.reason}});
    result["songs_refreshing"] = SongCore::API::Loading::AreSongsRefreshing();
    for (const auto& button : buttons()) result["buttons"].push_back(button.description);
    auto system = UnityEngine::EventSystems::EventSystem::get_current();
    result["event_system_enabled"] = system && system->get_isActiveAndEnabled();
    auto module = system ? system->get_currentInputModule() : nullptr;
    result["input_module_enabled"] = module && module->get_isActiveAndEnabled();
    for (auto* flow : UnityEngine::Object::FindObjectsOfType<HMUI::FlowCoordinator*>()) {
        if (!flow->get_isActivated()) continue;
        result["flows"].push_back({{"name", static_cast<std::string>(flow->get_gameObject()->get_name())},
                                  {"transition", flow->get_isInTransition()}, {"can_press_back", flow->CanPressBackButton()}});
    }
    return result;
}
inline Json command(const Json& request) {
    if (request.at("action") == "ui_snapshot") return snapshot();
    std::vector<Button> matches;
    for (auto& button : buttons()) {
        const bool matched = request.contains("label") ?
            std::find(button.description["labels"].begin(), button.description["labels"].end(), request["label"]) != button.description["labels"].end() :
            button.description["name"] == request.at("name");
        if (matched) matches.push_back(button);
    }
    if (matches.size() != 1) throw std::runtime_error("Expected one active, interactable UI button");
    auto result = matches.front().description;
    matches.front().object->get_onClick()->Invoke();
    return {{"clicked", result}};
}
}
