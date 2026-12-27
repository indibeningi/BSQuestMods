// "Quest Broadcast" page in the main menu and the status banner shown outside it.
#include "menu.hpp"
#include "encoder.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "pages.hpp"
#include "templates.hpp"
#include "ui.hpp"
#include "bsml/shared/BSML/FloatingScreen/FloatingScreen.hpp"
#include "GlobalNamespace/MainMenuViewController.hpp"
#include "HMUI/ViewController.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Quaternion.hpp"
#include <array>
#include <cstdio>

namespace broadcast::menu {
namespace {

constexpr std::array<const char*, 7> pageNames{"Live", "Video", "Camera", "Chat", "Voice", "Requests", "Title"};
constexpr std::size_t videoIndex = 1, cameraIndex = 2, chatIndex = 3;
struct View {
    std::array<Object, pageNames.size()> pages;
    std::array<Button, pageNames.size()> tabs;
    Text status, account, titlePreview, videoNote;
    Button toggle, login, import;
    std::array<Object, 3> custom; // Only with the "Custom" preset.
    std::string imported;
    std::size_t page = 0;
} view;
struct Sign {
    UnityW<BSML::FloatingScreen> screen;
    Text text;
    Button button;
} sign;
UnityW<GlobalNamespace::MainMenuViewController> mainMenu;

void refreshVideo();
void showPage(std::size_t page) {
    view.page = page;
    for (std::size_t i = 0; i < pageNames.size(); ++i) {
        if (view.pages[i]) view.pages[i]->SetActive(i == page);
        if (view.tabs[i]) view.tabs[i]->set_interactable(i != page);
    }
    showChatSample(page == chatIndex);
    if (page == videoIndex) refreshVideo(); // The camera view is changed on another page.
}
std::string describe() {
    if (const auto left = app::countdown(); left >= 0) return "The stream starts in " + std::to_string(left) + " s";
    const auto status = app::status();
    auto problem = status.message.empty() ? app::notice() : status.message;
    if (!problem.empty()) problem = "\n<color=#FF8C82><size=80%>" + problem + "</size></color>";
    using State = Broadcaster::State;
    switch (status.state) {
        case State::Connecting: return (status.offline ? "<color=#FFD166>Waiting for the network...</color>" : "Connecting...") + problem;
        case State::Reconnecting: return (status.offline ? "<color=#FFD166>No network: the stream goes on when it is back</color>" : "<color=#FFD166>Reconnecting...</color>") + problem;
        case State::Stopping: return "Finishing...";
        case State::Live: {
            if (feed::missing() == feed::Missing::Never) return "<color=#FFD166>Your stream does not show up on YouTube</color>\n<size=80%>Open YouTube Studio > Create > Go live</size>";
            if (feed::missing() == feed::Missing::Ended) return "<color=#FFD166>Your stream has ended on YouTube</color>\n<size=80%>To open another one, press End and Start</size>";
            char text[160];
            std::snprintf(text, sizeof text, "<color=#FF5C5C>LIVE</color>  %s   <size=80%%>%s  %dp%d  %.1f Mb/s</size>", elapsed(status.seconds).c_str(),
                name(status.codec), status.height, status.fps, status.kbps / 1000.0);
            return text + problem;
        }
        case State::Idle: break;
    }
    return "Not streaming" + problem;
}
void press() { app::busy() ? app::stop() : app::start(); }

void accountPressed() {
    view.imported.clear();
    if (app::login().active) app::cancelLogin();
    else if (app::signedIn()) app::signOut();
    else app::beginLogin();
}
std::string accountText() {
    const auto login = app::login();
    if (!login.code.empty()) return "Go to <color=#66C7FF>" + login.page + "</color> on your phone and type\n<size=170%>" + login.code + "</size>";
    if (login.active) return login.message;
    std::string missing;
    const bool ready = app::ready(missing);
    const char* help = app::settings().destination == Destination::YouTube
        ? "Press \"Sign in\" and type the code on your phone"
        : "Connect the headset to the PC and open Setup.cmd";
    std::string text = "Destination: " + app::destinationName() + (ready ? "" : "\n<color=#FFD166>" + missing + "</color>\n<size=85%>" + help + "</size>");
    const auto& extra = !view.imported.empty() ? view.imported : login.message;
    return extra.empty() ? text : text + "\n<size=85%>" + extra + "</size>";
}

void livePage(Transform* parent) {
    static constexpr std::array<std::string_view, 3> privacies{"Private", "Unlisted", "Public"};
    static constexpr std::array<std::string_view, 2> destinations{"YouTube account", "Server and key"};
    auto& settings = app::settings();
    view.toggle = button(parent, "Start", 0, 13, 50, 10, press);
    toggle(parent, "Start by itself when the game opens", -29, 2, &settings.autoStart, "On reaching the menu a countdown starts that you can cancel. Without a network, it waits for one.");
    slider(parent, "Countdown (s)", 29, 2, 5, 0, 60, 0, static_cast<float>(settings.countdownSeconds), [](float v) { app::settings().countdownSeconds = static_cast<int>(v); }, "Time to cancel the automatic stream.");
    choice(parent, "Destination", -29, -7, &settings.destination, destinations, nullptr, "With your account, the mod creates each broadcast with its title and visibility. With server and key, that is chosen in YouTube Studio.");
    choice(parent, "Visibility", 29, -7, &settings.privacy, privacies, nullptr, "Only with the YouTube account. With a key, what you have in YouTube Studio applies.");
    view.account = label(parent, "", -20, 3, 14);
    view.login = button(parent, "Sign in", -26, -34, 48, 7, accountPressed);
    view.import = button(parent, "Import key or credentials", 26, -34, 48, 7, [] { view.imported = app::importFile(); });
    hint(view.import, "Reads quest-broadcast-import.txt or .json from ModData/com.beatgames.beatsaber/Configs and then deletes it.");
}

void refreshVideo() {
    const auto video = app::settings().video;
    for (auto& object : view.custom) if (object) object->SetActive(video.preset == Preset::Custom);
    if (!view.videoNote) return;
    char text[160];
    std::snprintf(text, sizeof text, "%dx%d at %d fps, %.1f Mb/s with HEVC and %.1f Mb/s with H.264. Applies to the next stream.", video.width, video.height, video.fps,
        video.bitrateKbps(Codec::Hevc) / 1000.0, video.bitrateKbps(Codec::H264) / 1000.0);
    view.videoNote->set_text(text);
}
void videoPage(Transform* parent) {
    static constexpr std::array<std::string_view, 4> presets{"Light", "Balanced", "Quality", "Custom"};
    static constexpr std::array<std::string_view, 3> heights{"480p", "720p", "1080p"};
    static constexpr std::array<std::string_view, 2> rates{"30 fps", "60 fps"};
    // Lists work with indices.
    static int height, rate;
    auto& settings = app::settings();
    auto& video = settings.video;
    height = video.height == 480 ? 0 : video.height == 720 ? 1 : 2;
    rate = video.fps == 60;
    // Only what this headset encodes in hardware: in software it would take CPU away from the game.
    static std::vector<Codec> usable;
    static int codec;
    std::vector<std::string_view> codecs{"Automatic"};
    usable.clear();
    codec = 0;
    const auto& hardware = hardwareEncoders();
    for (const auto each : {Codec::Hevc, Codec::H264, Codec::Av1}) {
        if (hardware.known ? hardware.names[static_cast<std::size_t>(each)].empty() : each == Codec::Av1) continue;
        usable.push_back(each);
        codecs.push_back(name(each));
        if (static_cast<int>(video.codec) == static_cast<int>(each) + 1) codec = static_cast<int>(usable.size());
    }
    choice(parent, "Preset", -29, 21, &video.preset, presets, refreshVideo, "Light: 480p30. Balanced: 720p30. Quality: 720p60.");
    choice(parent, "Codec", -29, 13.5f, &codec, std::move(codecs), [] { app::settings().video.codec = codec == 0 ? CodecChoice::Auto : static_cast<CodecChoice>(static_cast<int>(usable[static_cast<std::size_t>(codec) - 1]) + 1); app::save(); },
        "Only the ones your headset encodes in hardware are shown. Automatic uses the most modern one the server accepts.");
    auto* resolution = choice(parent, "Resolution", -29, 6, &height, heights, [] { app::settings().video.height = std::array{480, 720, 1080}[height]; app::save(); refreshVideo(); }, "1080p is only noticeable with the smooth and fixed cameras: \"What you see\" does not have that much detail. It costs more GPU and needs more upload.");
    auto* frames = choice(parent, "Frame rate", -29, -1.5f, &rate, rates, [] { app::settings().video.fps = rate ? 60 : 30; app::save(); refreshVideo(); }, "60 fps doubles the copies per second.");
    auto* bitrate = slider(parent, "Mb/s (0: auto)", -29, -9, 0.5f, 0, 20, 1, static_cast<float>(video.kbps) / 1000, [](float v) { app::settings().video.kbps = static_cast<int>(v * 1000); refreshVideo(); }, "In automatic mode it depends on codec and resolution.");
    view.custom = {resolution->get_transform()->get_parent()->get_gameObject(), frames->get_transform()->get_parent()->get_gameObject(), bitrate};
    slider(parent, "Sound (kb/s)", -29, -16.5f, 32, 64, Settings::maxAudioKbps, 0, static_cast<float>(settings.audioKbps), [](float v) { app::settings().audioKbps = static_cast<int>(v); }, "Stereo AAC. Above 128, YouTube Studio may warn that it is high, but it does not reject it.");
    slider(parent, "Keyframe every (s)", -29, -24, 1, 1, 4, 0, static_cast<float>(video.keyframeSeconds), [](float v) { app::settings().video.keyframeSeconds = static_cast<int>(v); }, "YouTube recommends 2.");
    previewImage(parent, 29, 10.5f);
    toggle(parent, "Lower bitrate if the network struggles", 29, -11, &settings.adaptiveBitrate, "Avoids dropouts: lowers quality and recovers it gradually.");
    toggle(parent, "Constant bitrate", 29, -18, &video.constantBitrate, "What YouTube asks for.");
    toggle(parent, "Real-time priority", 29, -25, &video.realtime, "The encoder reserves capacity so it does not fall behind.");
    view.videoNote = label(parent, "", -40, 2.6f, 5);
    refreshVideo();
}

void refreshTitle() { if (view.titlePreview) view.titlePreview->set_text("Next title: " + app::preview(app::settings().title, true)); }
void titlePage(Transform* parent) {
    const auto field = [&](const char* text, float y, std::string* value) {
        auto* input = BSML::Lite::CreateStringSetting(parent, text, *value, {0, 0}, {0, -10, 0}, [value](StringW typed) { *value = static_cast<std::string>(typed); app::save(); refreshTitle(); });
        place(input, 12, y, 88, 8);
        caption(parent, text, -30, y);
        input->_textLengthLimit = 1000;
        input->_textView->set_enableWordWrapping(false);
        input->_textView->set_overflowMode(TMPro::TextOverflowModes::Ellipsis);
    };
    field("Title", 20, &app::settings().title);
    field("Description", 8, &app::settings().description);
    view.titlePreview = label(parent, "", -3, 3.2f, 8);
    label(parent, app::settings().destination == Destination::Rtmp
        ? "Variables: {day} {date} {time} {month} {year} {session} {break}\n<color=#FFD166>You stream with a key: title and description are set in YouTube Studio. With a YouTube account the mod sets them.</color>"
        : "Variables: {day} {date} {time} {month} {year} {session} {break}\nPublished in the Gaming category.", -15, 2.8f, 10);
    refreshTitle();
}

void refresh() {
    if (!view.status) return;
    view.status->set_text(describe());
    if (view.toggle) BSML::Lite::SetButtonText(view.toggle, app::busy() ? "End" : "Start");
    if (view.account) view.account->set_text(accountText());
    if (view.login) {
        const bool youtube = app::settings().destination == Destination::YouTube;
        view.login->get_gameObject()->SetActive(youtube);
        BSML::Lite::SetButtonText(view.login, app::login().active ? "Cancel" : app::signedIn() ? "Sign out" : "Sign in");
    }
}

void activate(HMUI::ViewController* controller, bool first, bool, bool) {
    if (first) {
        Transform* parent = controller->get_transform();
        for (std::size_t i = 0; i < pageNames.size(); ++i) view.tabs[i] = button(parent, pageNames[i], -49.5f + 16.5f * static_cast<float>(i), 37, 16, 7, [i] { showPage(i); });
        view.status = label(parent, "", 29, 4, 9);
        constexpr std::array builders{livePage, videoPage, cameraPage, chatPage, voicePage, requestPage, titlePage};
        for (std::size_t i = 0; i < builders.size(); ++i) {
            // An exception reaching BSML closes the game: better a half-built page.
            try { builders[i](group(parent, view.pages[i])); }
            catch (const std::exception& e) { LOG_ERROR("Page \"%s\": %s", pageNames[i], e.what()); }
        }
    }
    if (auto dropped = app::takeDropped(); !dropped.empty()) view.imported = std::move(dropped);
    showPage(view.page);
    refresh();
}

// Banner above the menu: only exists with the countdown, a broadcast or a problem.
void refreshSign(bool menuVisible) {
    const bool wanted = (menuVisible || (app::countdown() >= 0 && !app::playing())) && (app::busy() || !app::notice().empty() || !app::status().message.empty());
    if (!wanted) { if (sign.screen) sign.screen->get_gameObject()->SetActive(false); return; }
    if (!sign.screen) {
        sign.screen = BSML::FloatingScreen::CreateFloatingScreen({110, 13}, false, {0, 2.5f, 3.9f}, UnityEngine::Quaternion::Euler(-10, 0, 0), 0, true);
        Transform* parent = sign.screen->get_transform();
        sign.text = label(parent, "", 0, 4, 14);
        place(sign.text, -13, 0, 80, 14);
        sign.button = button(parent, "", 41, 0, 24, 8, press);
    }
    sign.screen->get_gameObject()->SetActive(true);
    sign.text->set_text(describe());
    BSML::Lite::SetButtonText(sign.button, app::countdown() >= 0 ? "Cancel" : app::busy() ? "End" : "Retry");
}

}

void tick() {
    if (!mainMenu) mainMenu = UnityEngine::Object::FindObjectOfType<GlobalNamespace::MainMenuViewController*>();
    const bool visible = mainMenu && mainMenu->get_isActivated() && mainMenu->get_isActiveAndEnabled();
    if (visible) app::menuReady();
    refreshSign(visible);
    const bool open = view.status && view.status->get_isActiveAndEnabled();
    if (open) refresh();
    if (!open) showChatSample(false);
    refreshPages();
}

bool previewVisible() { return (view.page == videoIndex || view.page == cameraIndex) && view.pages[view.page] && view.pages[view.page]->get_activeInHierarchy(); }

void forget() {
    const auto page = view.page;
    view = {};
    view.page = page;
    sign = {};
    mainMenu = nullptr;
    forgetPages();
}

void initialize() {
    BSML::Register::RegisterMainMenuViewControllerMethod("Quest Broadcast", "Quest Broadcast", "Stream live from the headset", activate);
    registerRequestTab();
}

}
