#include "pages.hpp"
#include "eye_preview.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "microphone.hpp"
#include "overlay.hpp"
#include "request_service.hpp"
#include "scene_camera.hpp"
#include "song_player.hpp"
#include "speaker.hpp"
#include "ui.hpp"
#include "worker.hpp"
#include "bsml/shared/BSML/Components/Settings/SliderSetting.hpp"
#include "UnityEngine/UI/RawImage.hpp"
#include <map>

namespace broadcast::menu {
namespace {

using Picture = UnityW<UnityEngine::UI::RawImage>;

struct CameraView {
    std::array<Object, 3> groups; // One per mode.
    Text note;
    std::vector<std::pair<UnityW<BSML::SliderSetting>, float*>> sliders; // Repositioned when the camera is fixed.
} camera;
std::vector<Picture> previews;
struct ChatView { Text note; std::array<Object, 2> places; std::vector<std::pair<UnityW<BSML::SliderSetting>, float*>> sliders; int editing = 0; } chat;
struct VoiceView { Text note; Button microphone; } voice;

// A list of requests with the details of the chosen one next to it. There are two: on the mod's page and next to the songs.
struct Row { Object root; Picture cover; Text title, state; Button pick; std::string key; };
struct List {
    std::vector<Row> rows;
    Object detail;
    Picture cover;
    Text name, about, note, empty;
    Button main, keep, remove, block, previous, next, queue, kept;
    std::string chosen, confirm; // Key of the chosen map, and of the one waiting to confirm its ban.
    int page = 0;
    bool saved = false;
    unsigned seen = 0;
};
std::array<List, 2> lists;
Object listGroup, limitGroup;
Button listTab, limitTab, pardon;
std::map<std::string, UnityW<UnityEngine::Texture2D>> covers;
std::mutex mutex;
std::vector<std::pair<std::string, paint::Bitmap>> loaded;
Worker& worker() { static auto* instance = new Worker; return *instance; }

BSML::SliderSetting* sliderOf(UnityEngine::GameObject* row) { return row->GetComponentInChildren<BSML::SliderSetting*>(true); }
// Float setting with its own place in settings().
UnityEngine::GameObject* number(Transform* parent, const char* text, float x, float y, float step, float low, float high, int digits, float* value, const char* help) {
    return slider(parent, text, x, y, step, low, high, digits, *value, [value](float v) { *value = v; }, help);
}
UnityEngine::GameObject* whole(Transform* parent, const char* text, float x, float y, int step, int low, int high, int* value, const char* help) {
    return slider(parent, text, x, y, static_cast<float>(step), static_cast<float>(low), static_cast<float>(high), 0, static_cast<float>(*value), [value](float v) { *value = static_cast<int>(std::lround(v)); }, help);
}

void refreshCamera() {
    const auto mode = static_cast<std::size_t>(app::settings().camera.mode);
    for (std::size_t i = 0; i < camera.groups.size(); ++i) if (camera.groups[i]) camera.groups[i]->SetActive(i == mode);
    if (camera.note) camera.note->set_text(app::cameraLighter() ? "<color=#FFD166>Frames were dropping in this level, so this camera draws less until it ends. The view is the same.</color>"
        : mode == 0 ? "<color=#FFD166>This view shows at most 55° (49° with full stabilisation). To see more or stabilise more, choose \"Smooth camera\" or \"Fixed camera\": up to 150°.</color>"
        : "Draws the scene again and costs performance. If frames drop while playing, it lowers its quality and keeps the view.");
}
void syncCamera() { for (auto& [each, value] : camera.sliders) if (each) each->set_Value(*value); }

}

void previewImage(Transform* parent, float x, float y) {
    previews.emplace_back(picture(parent, x, y, 48, 27));
    label(parent, "This is what the audience will see", y - 15.5f, 2.6f, 4, x, 48);
}

void cameraPage(Transform* parent) {
    static constexpr std::array<std::string_view, 3> modes{"What you see", "Smooth camera", "Fixed camera"};
    camera = {};
    auto& settings = app::settings();
    auto& own = settings.camera;
    choice(parent, "View", -29, 20, &own.mode, modes, [] { app::cameraChanged(); refreshCamera(); }, "Can be changed in the middle of a stream, also from the quick panel.");
    toggle(parent, "Hide chat and panel from the audience", 29, 20, &own.hidePanels, "Only with the behind and fixed views. In \"What you see\" everything you see is shown.");
    camera.note = label(parent, "", -41, 2.6f, 6);
    toggle(parent, "Use this view while playing too", 29, 11.5f, &own.inGame, "For the behind and fixed views. When off, \"What you see\" is streamed in levels, with at most 55°.");
    previewImage(parent, 29, -10);

    auto* headset = group(parent, camera.groups[0]);
    number(headset, "Field of view (°)", -29, 11, 5, 30, 70, 0, &settings.video.fov, "Vertical. With less you see closer. The limit is what the headset draws: about 55 on Quest 2. To see more, use \"Smooth camera\".");
    number(headset, "Move up or down (°)", -29, 2, 1, -20, 20, 0, &settings.video.tilt, "Moves the framing inside what you see. Try -8 if you want the sabers to show more.");
    number(headset, "Stabilise", -29, -7, 0.1f, 0, 1, 1, &settings.video.steady, "Removes head shake at no performance cost. In exchange it crops the edges a little.");
    toggle(headset, "Level horizon", -29, -16, &settings.video.steadyLevel, "Straightens small head tilts. Works with Stabilise.");

    auto* smooth = group(parent, camera.groups[1]);
    number(smooth, "Field of view (°)", -29, 11, 5, 40, CameraSettings::maxFov, 0, &own.fov, "Vertical. 90 is what Camera2 uses on PC; higher shows more of the room and stretches the edges.");
    number(smooth, "Turn smoothing", -29, 3, 0.1f, 0, CameraSettings::maxSmoothing, 1, &own.smoothing, "Higher moves the picture more calmly and takes longer to follow you. 1 is a third of a second.");
    number(smooth, "Movement smoothing", -29, -5, 0.1f, 0, CameraSettings::maxSmoothing, 1, &own.moveSmoothing, "For when you duck or dodge.");
    number(smooth, "Tilt (°)", -29, -13, 1, -30, 30, 0, &own.tilt, "Negative looks lower than you do: towards the sabers.");
    number(smooth, "Sideways (m)", -29, -21, 0.1f, -2, 2, 1, &own.offsetX, "Relative to your head.");
    number(smooth, "Height (m)", -29, -29, 0.1f, -1, 2, 1, &own.offsetY, "Relative to your head.");
    number(smooth, "Forward or back (m)", -29, -37, 0.1f, -3, 1, 1, &own.offsetZ, "Negative puts the camera behind you. At 0 you see from your eyes.");
    toggle(smooth, "Level horizon", 29, -30, &own.level, "The picture does not tilt even if you tilt your head.");
    toggle(smooth, "Look at me", 29, -37, &own.lookAtMe, "Points at your head instead of looking where you look. Useful if you raise it or move it away.");

    auto* fixed = group(parent, camera.groups[2]);
    const auto moved = [&](const char* text, float y, float step, float low, float high, int digits, float* value, const char* help) {
        camera.sliders.emplace_back(sliderOf(number(fixed, text, -29, y, step, low, high, digits, value, help)), value);
    };
    number(fixed, "Field of view (°)", -29, 13, 5, 30, CameraSettings::maxFov, 0, &own.fov, "Vertical.");
    moved("Left, right (m)", 5, 0.1f, -5, 5, 1, &own.x, "From the centre of the play area.");
    moved("Height (m)", -3, 0.1f, 0, 6, 1, &own.y, "From the floor.");
    moved("Back, forward (m)", -11, 0.1f, -6, 6, 1, &own.z, "Negative is behind you.");
    moved("Downwards (°)", -19, 1, -60, 80, 0, &own.pitch, "Tilt.");
    moved("Sideways (°)", -27, 5, -180, 180, 0, &own.yaw, "Turn.");
    toggle(fixed, "Look at me", -29, -35, &own.lookAtMe, "The camera stays put, but turns by itself to follow you. It ignores the angles above.");
    button(fixed, "Put it where I am", 16, -32, 34, 7, [] { scene_camera::placeHere(app::settings().camera); app::save(); syncCamera(); });
    button(fixed, "Default", 45, -32, 22, 7, [] {
        auto& value = app::settings().camera;
        const CameraSettings standard;
        value.x = standard.x; value.y = standard.y; value.z = standard.z; value.pitch = standard.pitch; value.yaw = standard.yaw; value.roll = 0;
        app::save();
        syncCamera();
    });
    refreshCamera();
}

void syncPlaces() { for (auto& [each, value] : chat.sliders) if (each) each->set_Value(*value); }
void showChatSample(bool shown) { overlay::showSample(shown && !app::live(), chat.editing == 1); }

void chatPage(Transform* parent) {
    static constexpr std::array<std::string_view, 2> places{"In the menu", "In levels"};
    auto& own = app::settings().chat;
    const int editing = chat.editing;
    chat = {};
    chat.editing = editing;
    auto* channel = BSML::Lite::CreateStringSetting(parent, "Channel", own.channel, {0, 0}, {0, -10, 0}, [](StringW typed) { app::settings().chat.channel = static_cast<std::string>(typed); app::save(); });
    place(channel, 12, 20, 88, 8);
    caption(parent, "Your channel", -30, 20);
    channel->_textLengthLimit = 200;
    hint(channel, "Your YouTube @name. If the stream is unlisted, paste its link. Not needed when signed in.");
    toggle(parent, "Show the chat", -29, 11, &own.enabled, "No sign-in needed. The stream has to be public or unlisted.");
    toggle(parent, "Hide commands (!bsr...)", 29, 11, &own.hideCommands, "The result is shown instead: who added which song, or why it was not possible.");
    toggle(parent, "In the menu", -29, 3, &own.inMenu, "Show it while you pick a song.");
    toggle(parent, "In levels", 29, 3, &own.inGame, "Show it while you play.");
    number(parent, "Text size", -29, -6, 0.1f, 0.6f, 2, 1, &own.textScale, "Applies to new messages.");
    number(parent, "Background", 29, -6, 0.05f, 0, 1, 2, &own.opacity, "0 is transparent.");
    choice(parent, "Place", -29, -15, &chat.editing, places, [] { for (int i = 0; i < 2; ++i) chat.places[static_cast<std::size_t>(i)]->SetActive(i == chat.editing); showChatSample(true); }, "This page shows a sample chat at the chosen spot.");
    number(parent, "Height", 29, -15, 0.05f, 0.25f, 1.5f, 2, &own.height, "Relative to its width.");
    for (std::size_t i = 0; i < 2; ++i) {
        auto* page = group(parent, chat.places[i]);
        auto& at = i == 0 ? own.menu : own.game;
        const auto moved = [&](const char* text, float x, float y, float low, float high, float* value, const char* help) {
            chat.sliders.emplace_back(sliderOf(number(page, text, x, y, 0.1f, low, high, 1, value, help)), value);
        };
        moved("Left, right (m)", -29, -24, -9, 9, &at.x, "You can also aim at the chat and move it with the controller's grip button.");
        moved("Height (m)", 29, -24, 0.2f, 9, &at.y, "From the floor, to the centre of the panel.");
        moved("Forward, back (m)", -29, -32, -9, 14, &at.z, "Negative is behind you.");
        moved("Width (m)", 29, -32, 0.6f, 6, &at.width, "The panel turns by itself to face you.");
        chat.places[i]->SetActive(static_cast<int>(i) == chat.editing);
    }
    chat.note = label(parent, "", -41, 2.8f, 6);
}

void voicePage(Transform* parent) {
    voice = {};
    auto& settings = app::settings();
    label(parent, "What the audience hears", 21, 3.4f, 5);
    number(parent, "Game", -29, 14, 0.05f, 0, 1.5f, 2, &settings.voice.game, "Music and hits, only in the stream: what you hear does not change. Lower it if it covers your voice. Applies right away.");
    toggle(parent, "Lower the game when I speak", -29, 7, &settings.voice.duck, "Only in the stream and with the microphone open: it drops quickly when you start and comes back gradually when you stop.");
    number(parent, "How much", 29, 7, 0.05f, 0, 1, 2, &settings.voice.duckAmount, "0 does not lower it; 1 silences it while you speak.");
    toggle(parent, "Start with the mic open", -29, 0, &settings.voice.openMicrophone, "Off: every stream starts muted and you open it from the quick panel.");
    number(parent, "Your voice", 29, 14, 0.1f, 0.2f, 6, 1, &settings.voice.gain, "How much the microphone is amplified. Applies right away.");
    voice.microphone = button(parent, "", 29, 0, 48, 7, [] { app::muteMicrophone(app::microphoneOpen()); });
    voice.note = label(parent, "", -5.5f, 2.8f, 4);
    toggle(parent, "Read the chat aloud", -29, -12, &settings.speech.enabled, "Uses Google's web voice. It does not read commands, links or your own messages.");
    toggle(parent, "Say who writes", 29, -12, &settings.speech.names, "");
    toggle(parent, "Read it in levels too", -29, -19, &settings.speech.inGame, "");
    toggle(parent, "Only Super Chats and members", 29, -19, &settings.speech.onlySpecial, "");
    toggle(parent, "Let the audience hear it", -29, -26, &settings.speech.inStream, "Puts the voice in the stream too.");
    number(parent, "Chat voice", 29, -26, 0.1f, 0, 1.5f, 1, &settings.speech.volume, "");
    number(parent, "Speed", -29, -33, 0.05f, 0.7f, 1.8f, 2, &settings.speech.rate, "");
    button(parent, "Try the voice", 29, -33, 48, 7, app::sayTest);
    toggle(parent, "Quick panel", -29, -40, &settings.quick.enabled, "The circle in the left corner while you stream. Keep aiming at it to open it.");
    number(parent, "Aim for (s)", 29, -40, 0.1f, 0.3f, 4, 1, &settings.quick.unlockSeconds, "So that a controller passing in front triggers nothing.");
}

// ---- Requests ----

namespace {

void press(const std::string& key) {
    for (const auto& item : requests::list()) if (item.song.key == key) item.state == requests::State::Ready ? songs::play(item.song.hash, key, item.saved) : requests::accept(key);
}

std::string clock(int seconds) { char text[16]; std::snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60); return text; }
std::string plain(const std::string& text) { return "<noparse>" + text + "</noparse>"; } // Anyone writes the names.
std::string stateOf(const requests::Request& item) {
    using requests::State;
    return item.state == State::Ready ? "<color=#5CFF8A>Downloaded</color>" : item.state == State::Downloading ? "<color=#66C7FF>Downloading, " + std::to_string(static_cast<int>(item.progress * 100)) + " %</color>"
        : item.state == State::Failed ? "<color=#FF8C82>" + item.problem + "</color>" : "Not downloaded";
}
void show(Picture& image, const std::string& key, const std::string& url) {
    const auto cover = covers.find(key);
    const bool ready = cover != covers.end() && cover->second;
    image->set_texture(ready ? cover->second.ptr() : nullptr);
    image->set_color(ready ? UnityEngine::Color{1, 1, 1, 1} : UnityEngine::Color{1, 1, 1, 0.1f});
    if (cover != covers.end()) return;
    covers[key] = nullptr;
    worker().post([key, url] { auto bitmap = paint::thumbnail(url, 192); std::lock_guard lock(mutex); loaded.emplace_back(key, std::move(bitmap)); });
}

void fill(List& list) {
    using requests::State;
    if (list.rows.empty() || !list.rows[0].root) return;
    std::vector<requests::Request> shown;
    int saved = 0, queue = 0;
    for (auto& item : requests::list()) {
        ++(item.saved ? saved : queue);
        if (item.saved == list.saved) shown.push_back(std::move(item));
    }
    const int size = static_cast<int>(list.rows.size()), pages = std::max(1, (static_cast<int>(shown.size()) + size - 1) / size);
    list.page = std::clamp(list.page, 0, pages - 1);
    list.previous->get_gameObject()->SetActive(pages > 1);
    list.next->get_gameObject()->SetActive(pages > 1);
    list.previous->set_interactable(list.page > 0);
    list.next->set_interactable(list.page + 1 < pages);
    BSML::Lite::SetButtonText(list.queue, "In queue (" + std::to_string(queue) + ")");
    BSML::Lite::SetButtonText(list.kept, "Saved (" + std::to_string(saved) + ")");
    list.queue->set_interactable(list.saved);
    list.kept->set_interactable(!list.saved);
    list.note->set_text(pages > 1 ? std::to_string(list.page + 1) + " of " + std::to_string(pages) : "");
    list.empty->set_text(!songs::note().empty() ? songs::note() : !shown.empty() ? "" : list.saved ? "You have not saved any" : "Nobody has requested anything yet.\n<size=80%><color=#AAAAAA>In the chat, request with !bsr and the BeatSaver code</color></size>");
    const auto chosen = std::find_if(shown.begin(), shown.end(), [&](const auto& item) { return item.song.key == list.chosen; });
    const auto* picked = chosen != shown.end() ? &*chosen : shown.empty() ? nullptr : &shown[static_cast<std::size_t>(list.page * size)];
    list.chosen = picked ? picked->song.key : "";
    for (int i = 0; i < size; ++i) {
        auto& row = list.rows[static_cast<std::size_t>(i)];
        const auto index = static_cast<std::size_t>(list.page * size + i);
        row.root->SetActive(index < shown.size());
        row.key.clear();
        if (index >= shown.size()) continue;
        const auto& item = shown[index];
        row.key = item.song.key;
        row.title->set_text(plain(item.song.name));
        row.state->set_text("<color=#66C7FF>" + plain(item.user) + "</color>  " + stateOf(item));
        row.pick->set_interactable(row.key != list.chosen); // The chosen one stays highlighted.
        show(row.cover, item.song.key, item.song.cover);
    }
    list.detail->SetActive(picked != nullptr);
    if (!picked) return;
    const auto& song = picked->song;
    show(list.cover, song.key, song.cover);
    char numbers[120];
    std::snprintf(numbers, sizeof numbers, "%s   %.1f notes/s   %d %%", clock(song.seconds).c_str(), song.nps, static_cast<int>(song.score * 100));
    list.name->set_text(plain(song.name));
    list.about->set_text(plain(song.mapper) + "\n" + numbers + "\n<color=#AAAAAA>!bsr " + song.key + "</color>\n<color=#66C7FF>" + plain(picked->user) + "</color>");
    BSML::Lite::SetButtonText(list.main, picked->state == State::Ready ? "Play" : picked->state == State::Downloading ? std::to_string(static_cast<int>(picked->progress * 100)) + " %" : picked->state == State::Failed ? "Retry" : "Download");
    list.main->set_interactable(picked->state != State::Downloading);
    BSML::Lite::SetButtonText(list.keep, picked->saved ? "Queue" : "Save");
    BSML::Lite::SetButtonText(list.block, list.confirm == song.key ? "Press again to ban" : "Ban whoever asked");
}

void build(List& list, Transform* parent, float width, float top) {
    list = {};
    constexpr float step = 10.5f;
    const float left = -width / 2, half = width * 0.5f - 2, middle = left + half / 2, right = width / 4 + 1, side = width / 2 - 2;
    const auto turn = [&list](bool saved) { return [&list, saved] { list.saved = saved; list.page = 0; list.chosen.clear(); list.seen = 0; }; };
    list.queue = button(parent, "", left + half / 4, top, half / 2 - 1, 7, turn(false));
    list.kept = button(parent, "", left + half * 3 / 4, top, half / 2 - 1, 7, turn(true));
    for (int i = 0; i < 4; ++i) {
        auto& row = list.rows.emplace_back();
        auto* page = group(parent, row.root);
        const float y = top - 9.5f - step * static_cast<float>(i);
        row.pick = button(page, "", middle, y, half, 9.8f, [&list, i] { list.chosen = list.rows[static_cast<std::size_t>(i)].key; list.confirm.clear(); list.seen = 0; });
        row.cover = picture(page, left + 5.5f, y, 8, 8);
        const auto line = [&](float at, float size) {
            auto text = label(page, "", at, size, 4.5f, left + 11 + (half - 13) / 2, half - 13);
            text->set_alignment(TMPro::TextAlignmentOptions::MidlineLeft);
            text->set_overflowMode(TMPro::TextOverflowModes::Ellipsis);
            text->set_enableWordWrapping(false);
            text->set_raycastTarget(false);
            return text;
        };
        row.title = line(y + 2, 3.4f);
        row.state = line(y - 2, 2.7f);
        row.root->SetActive(false);
    }
    const float bottom = top - 9.5f - step * 4 + 1;
    list.previous = button(parent, "<", left + 6, bottom, 11, 6.5f, [&list] { --list.page; list.chosen.clear(); list.seen = 0; });
    list.next = button(parent, ">", left + half - 6, bottom, 11, 6.5f, [&list] { ++list.page; list.chosen.clear(); list.seen = 0; });
    list.note = label(parent, "", bottom, 3, 6, middle, half - 26);
    list.empty = label(parent, "", top - 22, 3.6f, 14, middle, half);

    auto* page = group(parent, list.detail);
    list.cover = picture(page, right - side / 2 + 9, top - 6, 18, 18);
    const auto text = [&](float y, float size, float height, float x, float room) {
        auto created = label(page, "", y, size, height, x, room);
        created->set_alignment(TMPro::TextAlignmentOptions::Left);
        created->set_overflowMode(TMPro::TextOverflowModes::Ellipsis);
        return created;
    };
    list.about = text(top - 6, 2.9f, 18, right + 10, side - 21);
    list.name = text(top - 20, 4, 9, right, side);
    const auto act = [&list](auto action) { return [&list, action] { if (const auto key = list.chosen; !key.empty()) action(key); list.seen = 0; }; };
    list.main = button(page, "", right, top - 30, side, 9, act(press));
    list.keep = button(page, "", right - side / 4 - 0.5f, top - 39, side / 2 - 1, 7, act([&list](const std::string& key) { requests::keep(key, !list.saved); }));
    list.remove = button(page, "Remove", right + side / 4 + 0.5f, top - 39, side / 2 - 1, 7, act([](const std::string& key) { requests::ignore(key); }));
    list.block = button(page, "", right, top - 47, side, 6.5f, act([&list](const std::string& key) {
        if (list.confirm == key) requests::block(key, true);
        list.confirm = list.confirm == key ? "" : key;
    }));
    hint(list.remove, "Removes it from the list. If it was already downloaded, the map stays.");
    hint(list.block, "Removes their requests and accepts no more from that person. Undo it in Settings.");
    list.detail->SetActive(false);
}

// Zero in these settings means there is no limit.
void unlimited(UnityEngine::GameObject* row, const char* unit) {
    auto* created = sliderOf(row);
    created->formatter = [unit = std::string(unit)](float value) -> StringW {
        if (value < 0.01f) return "No limit";
        char text[40];
        std::snprintf(text, sizeof text, value == std::round(value) ? "%.0f %s" : "%.1f %s", value, unit.c_str());
        return text;
    };
    created->set_Value(created->get_Value()); // So that it writes it with its own words.
}

}

void requestPage(Transform* parent) {
    auto& limits = app::settings().requests;
    const auto show = [](bool list) { return [list] { listGroup->SetActive(list); limitGroup->SetActive(!list); listTab->set_interactable(!list); limitTab->set_interactable(list); }; };
    listTab = button(parent, "Requests", -42, 21, 28, 7, show(true));
    limitTab = button(parent, "Settings", -13, 21, 28, 7, show(false));
    toggle(parent, "List open", 29, 21, &limits.open, "Closed, only you and your moderators can request. Also with !open and !close in the chat.");
    build(lists[0], group(parent, listGroup), 112, 12);

    auto* page = group(parent, limitGroup);
    toggle(page, "Accept requests from the chat", -29, 11, &limits.enabled, "Off, the mod ignores !bsr.");
    label(page, "<color=#AAAAAA>!bsr code requests a map\n!oops removes your last request</color>", 11, 2.8f, 8, 29, 54);
    label(page, "How many", 2.5f, 3.4f, 5);
    whole(page, "Per person", -29, -4, 1, 1, 20, &limits.perUser, "Requests at once from each viewer.");
    whole(page, "In total", 29, -4, 5, 5, 100, &limits.maxQueue, "With the list full no more are accepted.");
    label(page, "Which maps (you and your moderators skip these)", -12.5f, 3.4f, 5);
    unlimited(whole(page, "Maximum length", -29, -19, 1, 0, 30, &limits.maxMinutes, "How long the song lasts."), "min");
    unlimited(number(page, "Maximum speed", 29, -19, 0.5f, 0, 20, 1, &limits.maxNps, "Notes per second of its densest difficulty."), "notes/s");
    unlimited(whole(page, "Minimum rating", -29, -28, 5, 0, 95, &limits.minScore, "The one it has on BeatSaver."), "%");
    pardon = button(page, "", 29, -28, 48, 7, requests::unblockAll);
    show(true)();
}

void registerRequestTab() {
    BSML::Register::RegisterGameplaySetupTab("Requests", [](UnityEngine::GameObject* object, bool first) {
        if (!first) return;
        try { build(lists[1], object->get_transform(), 96, 26); } catch (const std::exception& e) { LOG_ERROR("Requests tab: %s", e.what()); }
    }, BSML::MenuType::Solo);
}

void refreshPages() {
    const auto visible = [](auto& text) { return text && text->get_isActiveAndEnabled(); };
    songs::tick();
    for (auto& image : previews) if (image && image->get_isActiveAndEnabled()) {
        auto* texture = app::cameraMode() == CameraMode::Headset ? eye_preview::texture() : scene_camera::preview();
        if (image->get_texture().unsafePtr() != texture) image->set_texture(texture);
        const float light = texture ? 1 : 0.1f; // No picture yet, a dark gap.
        image->set_color({light, light, light, 1});
    }
    if (visible(chat.note)) {
        const auto source = chat::parseSource(app::settings().chat.channel);
        chat.note->set_text(app::live() ? feed::header().status : source.page.empty() && source.video.empty() && app::settings().destination == Destination::Rtmp
            ? "<color=#FFD166>Type your @channel so the chat connects by itself on every stream</color>" : "The chat connects by itself a few seconds after starting");
    }
    if (visible(voice.note)) {
        const bool open = app::microphoneOpen();
        BSML::Lite::SetButtonText(voice.microphone, open ? "Mute" : app::live() ? "Open the microphone" : "Test the microphone");
        std::string bars(static_cast<std::size_t>(microphone::level() * 24), '|');
        voice.note->set_text(open ? "<color=#5CFF8A>" + bars + "</color>" : !app::microphoneNote().empty() ? "<color=#FFD166>" + app::microphoneNote() + "</color>" : !speaker::problem().empty() ? "<color=#FF8C82>" + speaker::problem() + "</color>" : "Muted");
    }
    {
        std::lock_guard lock(mutex);
        for (auto& [key, bitmap] : loaded) { covers[key] = overlay::upload(bitmap); for (auto& list : lists) list.seen = 0; }
        loaded.clear();
    }
    static unsigned note = 0;
    if (songs::version() != note) { note = songs::version(); for (auto& list : lists) list.seen = 0; }
    if (pardon && pardon->get_isActiveAndEnabled()) {
        const auto blocked = requests::blocked();
        BSML::Lite::SetButtonText(pardon, blocked ? "Pardon the banned (" + std::to_string(blocked) + ")" : "Nobody is banned");
        pardon->set_interactable(blocked > 0);
    }
    for (auto& list : lists) if (visible(list.note) && list.seen != requests::version()) { list.seen = requests::version(); fill(list); }
}

void forgetPages() {
    camera = {};
    previews.clear();
    chat = {};
    voice = {};
    lists = {};
    listGroup = limitGroup = nullptr;
    listTab = limitTab = pardon = nullptr;
    covers.clear();
}

}
