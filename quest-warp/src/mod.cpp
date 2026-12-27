// What ties the core to the game: starting it on load, and a page in Options > Mod Settings.
#include "warp_core.h"
#include "../vendor/bsquest-common/update_notice.hpp"

#include "scotland2/shared/modloader.h"
#if QW_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
namespace il2cpp_functions = i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#endif
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML/Components/Settings/ToggleSetting.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "HMUI/ViewController.hpp"
#include "TMPro/TextAlignmentOptions.hpp"
#include "UnityEngine/Application.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/TextAnchor.hpp"
#include "UnityEngine/UI/Button.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/UI/HorizontalLayoutGroup.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include "UnityEngine/UI/VerticalLayoutGroup.hpp"

#include <cstdio>
#include <string>

namespace {
UnityW<HMUI::ViewController> page;
UnityW<HMUI::CurvedTextMeshPro> statusText;
UnityW<HMUI::CurvedTextMeshPro> termsText;
UnityW<UnityEngine::UI::Button> registerButton;
UnityW<BSML::ToggleSetting> useToggle;
UnityW<BSML::ToggleSetting> fallbackToggle;
bool refreshing = false;

std::string megabytes(uint64_t bytes) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f MB", bytes / 1e6);
    return text;
}

// The text comes from Cloudflare or the system: it must not be read as markup.
std::string plain(const char* text) {
    std::string result = text;
    for (char& character : result)
        if (character == '<') character = '(';
        else if (character == '>') character = ')';
    return result;
}

// What the kill switch is doing, in one or two lines.
std::string sealed(const QwStatus& status) {
    if (!status.udp_guarded)
        return "<color=#FF8C82>Kill switch on, but UDP cannot be blocked on this system.</color>";
    if (!status.has_account)
        return "<color=#FF8C82>Kill switch on with no WARP device: the game has NO internet.\n"
               "Register, or turn the kill switch off.</color>";
    if (status.failure[0])
        return "<color=#FF8C82>WARP is failing: the game has NO internet.\n"
               "Turn the kill switch off to connect directly.</color>\n" + plain(status.failure);
    return "<color=#66E6A3>Kill switch on: nothing reaches the internet outside WARP.</color>";
}

std::string describe(const QwStatus& status) {
    std::string text;
    if (!status.hooked && status.kill_switch)
        text = "<color=#FF8C82>KILL SWITCH FAILED: the game could not be redirected. Nothing is protected.</color>";
    else if (!status.hooked) text = "<color=#FF8C82>The game could not be redirected. Everything goes direct.</color>";
    else if (status.kill_switch) text = sealed(status);
    else if (!status.has_account) text = "<color=#FFD36E>No WARP device yet. Everything goes direct.</color>";
    else if (!status.enabled) text = "Off: everything goes direct.";
    else text = "<color=#66E6A3>The game goes through Cloudflare WARP.</color>";

    if (status.server[0]) text += std::string("\nServer ") + status.server;
    text += "\nConnections: " + std::to_string(status.through_warp) + " via WARP, " + std::to_string(status.direct) +
            " direct, " + std::to_string(status.failed) + " failed";
    text += "\nSent " + megabytes(status.sent) + ", received " + megabytes(status.received);

    const auto detail = plain(status.detail);
    switch (status.message) {
        case QW_REGISTERING: text += "\nRegistering the device..."; break;
        case QW_REGISTERED: text += "\n<color=#66E6A3>Device registered.</color>"; break;
        case QW_REGISTER_FAILED: text += "\n<color=#FF8C82>Registration failed: " + detail + "</color>"; break;
        case QW_TESTING: text += "\nTesting..."; break;
        case QW_TEST_PASSED: text += "\n<color=#66E6A3>Test passed: " + detail + "</color>"; break;
        case QW_TEST_FAILED: text += "\n<color=#FF8C82>Test failed: " + detail + "</color>"; break;
        case QW_BAD_ACCOUNT: text += "\n<color=#FF8C82>device.json is not valid: " + detail + "</color>"; break;
        case QW_HOOK_FAILED: text += "\n<color=#FF8C82>" + detail + "</color>"; break;
        default: break;
    }
    return text;
}

// Once a second while the page is visible.
void refresh() {
    if (!page || !statusText || !page->get_isActiveAndEnabled()) {
        refreshing = false;
        return;
    }
    QwStatus status;
    qw_status(&status);
    statusText->set_text(describe(status));
    const bool missing = !status.has_account;
    if (registerButton) registerButton->get_gameObject()->SetActive(missing);
    // The kill switch overrides the other two.
    if (useToggle) useToggle->set_interactable(!status.kill_switch);
    if (fallbackToggle) fallbackToggle->set_interactable(!status.kill_switch);
    if (termsText) termsText->get_gameObject()->SetActive(missing);
    BSML::MainThreadScheduler::ScheduleAfterTime(1.0f, refresh);
}

void height(UnityEngine::Component* component, float value) {
    auto object = component->get_gameObject();
    auto layout = object->GetComponent<UnityEngine::UI::LayoutElement*>();
    if (!layout) layout = object->AddComponent<UnityEngine::UI::LayoutElement*>();
    layout->set_minHeight(value);
    layout->set_preferredHeight(value);
    layout->set_flexibleHeight(0);
}

void build(HMUI::ViewController* view) {
    QwStatus status;
    qw_status(&status);

    auto group = BSML::Lite::CreateVerticalLayoutGroup(view->get_transform());
    group->get_gameObject()->GetComponent<UnityEngine::UI::ContentSizeFitter*>()->set_enabled(false);
    group->set_childAlignment(UnityEngine::TextAnchor::UpperCenter);
    group->set_spacing(0.5f);
    group->set_childControlHeight(true);
    group->set_childForceExpandHeight(false);
    // Mod Settings draws OK and Cancel at the bottom: nothing may go below y = -29.
    auto rect = group->get_rectTransform();
    rect->set_anchorMin({0.5f, 0.5f});
    rect->set_anchorMax({0.5f, 0.5f});
    rect->set_pivot({0.5f, 0.5f});
    rect->set_anchoredPosition({0, 6});
    rect->set_sizeDelta({112, 68});
    auto parent = group->get_transform();

    statusText = BSML::Lite::CreateText(parent, "", TMPro::FontStyles::Normal, 3.0f);
    statusText->set_alignment(TMPro::TextAlignmentOptions::Center);
    height(statusText.ptr(), 21);
    BSML::Lite::CreateToggle(parent, "Kill switch: no internet without WARP", status.kill_switch,
                             [](bool value) { qw_set_kill_switch(value); });
    useToggle = BSML::Lite::CreateToggle(parent, "Use WARP in the game", status.enabled,
                                         [](bool value) { qw_set_enabled(value); });
    fallbackToggle = BSML::Lite::CreateToggle(parent, "If WARP fails, connect directly", status.fallback,
                                              [](bool value) { qw_set_fallback(value); });

    auto row = BSML::Lite::CreateHorizontalLayoutGroup(parent);
    row->set_spacing(2);
    row->set_childAlignment(UnityEngine::TextAnchor::MiddleCenter);
    height(row, 9);
    BSML::Lite::CreateUIButton(row->get_transform(), "Test connection", [] { qw_test(); });
    registerButton = BSML::Lite::CreateUIButton(row->get_transform(), "Accept and register", [] { qw_register(); });

    termsText = BSML::Lite::CreateText(parent,
        "Registering creates an anonymous device and accepts Cloudflare's terms:\ncloudflare.com/application/terms",
        TMPro::FontStyles::Normal, 2.4f);
    termsText->set_alignment(TMPro::TextAlignmentOptions::Center);
    height(termsText.ptr(), 7);
}

void activate(HMUI::ViewController* view, bool first, bool, bool) {
    page = view;
    if (first) build(view);
    if (!refreshing) {
        refreshing = true;
        refresh();
    }
}
}

// The network is redirected before this, by libquest-warp-core.so as soon as the loader opens it. The menu lives in
// mods/ because in early_mods Scotland2 can skip late_load, and then there is no menu.
extern "C" __attribute__((visibility("default"))) void setup(CModInfo* info) noexcept {
    *info = CModInfo{"quest-warp", QW_VERSION, 0};
}

extern "C" __attribute__((visibility("default"))) void late_load() noexcept {
    try {
#if QW_GAME_GENERATION >= 4503
        il2cpp_functions::initialize();
#else
        il2cpp_functions::Init();
#endif
        // The network part works on any version; the menu is built for one.
        const std::string game = UnityEngine::Application::get_version();
        const std::string built = QW_GAME_VERSION;
        const std::string release = built.substr(0, built.find('_'));
        if (game != release && !game.starts_with(release + "_")) return;
        BSML::Init();
        BSML::Register::RegisterSettingsMenu("Quest WARP", activate, false);
        bsqm::registerUpdateNotice("quest-warp", "Quest WARP", QW_VERSION, release.c_str());
    } catch (...) {
        // Without the menu the redirection keeps working with the saved settings.
    }
}
