#pragma once
// Pieces of the menu interface: each one is placed by hand inside its 112 x 90 page.
#include "app.hpp"
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/Helpers/getters.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "HMUI/InputFieldView.hpp"
#include "TMPro/TextAlignmentOptions.hpp"
#include "TMPro/TextOverflowModes.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/UI/RawImage.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace broadcast::menu {

using UnityEngine::Transform;
using Object = UnityW<UnityEngine::GameObject>;
using Text = UnityW<HMUI::CurvedTextMeshPro>;
using Button = UnityW<UnityEngine::UI::Button>;

inline void place(UnityEngine::Component* component, float x, float y, float width, float height) {
    auto rect = component->get_transform()->GetComponent<UnityEngine::RectTransform*>();
    rect->set_anchorMin({0.5f, 0.5f});
    rect->set_anchorMax({0.5f, 0.5f});
    rect->set_pivot({0.5f, 0.5f});
    rect->set_sizeDelta({width, height});
    rect->set_anchoredPosition({x, y});
}
// Name of a setting, in the left half of its column.
inline void caption(Transform* parent, const char* text, float x, float y) {
    auto* created = BSML::Lite::CreateText(parent, text, TMPro::FontStyles::Normal, 3, {0, 0}, {26, 7});
    created->set_alignment(TMPro::TextAlignmentOptions::MidlineLeft);
    place(created, x - 14, y, 26, 7);
}
inline Text label(Transform* parent, const std::string& text, float y, float size, float height, float x = 0, float width = 112) {
    auto* created = BSML::Lite::CreateText(parent, text, TMPro::FontStyles::Normal, size, {x, y}, {width, height});
    created->set_alignment(TMPro::TextAlignmentOptions::Center);
    return created;
}
inline Button button(Transform* parent, const std::string& text, float x, float y, float width, float height, std::function<void()> click) {
    auto* created = BSML::Lite::CreateUIButton(parent, text, UnityEngine::Vector2{x, y}, UnityEngine::Vector2{width, height}, std::move(click));
    place(created, x, y, width, height);
    BSML::Lite::SetButtonTextSize(created, 3);
    return created;
}
// BSML's one throws if created without an image, and here it always arrives later.
inline UnityEngine::UI::RawImage* picture(Transform* parent, float x, float y, float width, float height) {
    auto* object = UnityEngine::GameObject::New_ctor("QuestBroadcastPicture");
    auto image = object->AddComponent<UnityEngine::UI::RawImage*>();
    image->get_transform()->SetParent(parent, false);
    image->set_material(BSML::Helpers::GetUINoGlowMat());
    image->set_raycastTarget(false);
    place(image, x, y, width, height);
    return image;
}
inline void hint(UnityEngine::Component* component, const char* text) { BSML::Lite::AddHoverHint(component->get_gameObject(), text); }

template <class Value>
void toggle(Transform* parent, const char* text, float x, float y, Value* value, const char* help) {
    auto* created = BSML::Lite::CreateToggle(parent, text, *value, {0, 0}, [value](bool on) { *value = on; app::save(); });
    place(created, x, y, 54, 7);
    if (created->text) created->text->set_fontSize(3);
    hint(created, help);
}
// Returns a container with the text and the slider.
inline UnityEngine::GameObject* slider(Transform* parent, const char* text, float x, float y, float step, float low, float high, int digits, float value, std::function<void(float)> change, const char* help) {
    auto* row = UnityEngine::GameObject::New_ctor("QuestBroadcastSlider");
    auto rect = row->AddComponent<UnityEngine::RectTransform*>();
    rect->SetParent(parent, false);
    place(rect, x, y, 54, 7);
    caption(rect, text, 0, 0);
    auto* created = BSML::Lite::CreateSliderSetting(rect, "", step, value, low, high, 0, true, UnityEngine::Vector2{0, 0}, [change = std::move(change)](float v) { change(v); app::save(); });
    created->digits = digits;
    created->isInt = digits == 0;
    place(created, 14, 0, 27, 7);
    // The slider takes its whole slot, without reserving room for BSML's text.
    auto inner = created->slider->get_transform()->GetComponent<UnityEngine::RectTransform*>();
    inner->set_anchorMin({0, 0});
    inner->set_anchorMax({1, 1});
    inner->set_pivot({0.5f, 0.5f});
    inner->set_sizeDelta({0, 0});
    inner->set_anchoredPosition({0, 0});
    hint(created, help);
    return row;
}
// List of texts for an enum starting at zero.
template <class Enum>
BSML::DropdownListSetting* choice(Transform* parent, const char* text, float x, float y, Enum* value, std::vector<std::string_view> names, std::function<void()> changed, const char* help) {
    auto list = names;
    const auto chosenNow = std::min(static_cast<std::size_t>(*value), names.size() - 1);
    auto* created = BSML::Lite::CreateDropdown(parent, text, std::string(names[chosenNow]), std::span<std::string_view>(list), [=](StringW chosen) {
        const std::string name = chosen;
        for (std::size_t i = 0; i < names.size(); ++i) if (names[i] == name) *value = static_cast<Enum>(i);
        app::save();
        if (changed) changed();
    });
    // BSML compares texts and fails with accents: it stays on the first one.
    if (created->index != static_cast<int>(chosenNow)) {
        created->index = static_cast<int>(chosenNow);
        created->dropdown->SelectCellWithIdx(created->index);
        created->UpdateState();
    }
    // The list and its text share a container.
    place(created->get_transform()->get_parent(), x, y, 54, 7);
    hint(created, help);
    return created;
}
template <class Enum, std::size_t Size>
BSML::DropdownListSetting* choice(Transform* parent, const char* text, float x, float y, Enum* value, const std::array<std::string_view, Size>& names, std::function<void()> changed, const char* help) {
    return choice(parent, text, x, y, value, std::vector<std::string_view>(names.begin(), names.end()), std::move(changed), help);
}

// Container that fills the whole page.
inline Transform* group(Transform* parent, Object& out) {
    auto* object = UnityEngine::GameObject::New_ctor("QuestBroadcastPage");
    auto rect = object->AddComponent<UnityEngine::RectTransform*>();
    rect->SetParent(parent, false);
    rect->set_anchorMin({0, 0});
    rect->set_anchorMax({1, 1});
    rect->set_sizeDelta({0, 0});
    rect->set_anchoredPosition({0, 0});
    out = object;
    return rect;
}

}
