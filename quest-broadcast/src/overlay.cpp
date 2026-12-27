#include "overlay.hpp"
#include "app.hpp"
#include "feed.hpp"
#include "log.hpp"
#include "pages.hpp"
#include "quick_panel.hpp"
#include "request_service.hpp"
#include "scene_camera.hpp"
#include "song_player.hpp"
#include "templates.hpp"
#include "worker.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "bsml/shared/BSML/FloatingScreen/FloatingScreen.hpp"
#include "bsml/shared/Helpers/getters.hpp"
#include "metacore/shared/input.hpp"
#include "GlobalNamespace/VRController.hpp"
#include "UnityEngine/AdditionalCanvasShaderChannels.hpp"
#include "UnityEngine/Canvas.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Quaternion.hpp"
#include "UnityEngine/Rect.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/RenderMode.hpp"
#include "UnityEngine/TextureFormat.hpp"
#include "UnityEngine/TextureWrapMode.hpp"
#include "UnityEngine/FilterMode.hpp"
#include "UnityEngine/Time.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/UI/RawImage.hpp"
#include "UnityEngine/Vector3.hpp"
#include "UnityEngine/XR/XRNode.hpp"
#include <cmath>
#include <deque>
#include <optional>

namespace broadcast::overlay {
namespace {

using UnityEngine::Vector3;
using Object = UnityW<UnityEngine::GameObject>;
using Picture = UnityW<UnityEngine::UI::RawImage>;

struct Item { std::string id, authorId; Picture image; float height = 0; };
struct Chat {
    UnityW<BSML::FloatingScreen> root;
    Picture back, header;
    std::optional<cards::Header> shown;
    std::deque<Item> items; // The first one is the newest.
    std::deque<feed::Change> pending;
    float height = 0, headerHeight = 0, textScale = 0, scroll = 0; // `scroll`: how much the last one still has to show.
    Place place{0, 0, 0, 0};
    int layer = -1;
    bool dirty = true;
    quick::FocusLock lock; // Like the quick panel: you have to aim for a while before you can press.
} chat;

struct Quick {
    UnityW<BSML::FloatingScreen> screen;
    Picture image;
    quick::FocusLock lock;
    std::optional<cards::Quick> painted;
    bool paintedOpen = false, open = false;
    Place place{0, 0, 0, 0};
    int layer = -1;
} corner;

// Request window, opened from the chat header.
struct Board {
    UnityW<BSML::FloatingScreen> screen;
    Picture image;
    Place place{0, 0, 0, 0};
    cards::Board state;
    std::string confirm;
    float confirming = 0, away = 0;
    int page = 0, layer = -1;
    unsigned seen = 0, noted = 0;
    bool open = false, showSaved = false, trigger = true, dirty = true, interactive = true;
} window;

bool sampling = false, sampleInGame = false;

// Warning that something is wrong with the stream. Separate from the chat, which may be hidden or gone.
struct Alarm {
    UnityW<BSML::FloatingScreen> screen;
    Picture image;
    float left = 0;
    bool live = false; // Whether it was shown with a broadcast running.
    int layer = -1;
} warning;

std::mutex mutex;
paint::Bitmap ready, readyHeader, readyBoard, readyAlarm; // Last finished drawings.
bool readyOpen = false;
Worker& painter() { static auto* instance = new Worker; return *instance; }
Worker& headerPainter() { static auto* instance = new Worker; return *instance; }
Worker& boardPainter() { static auto* instance = new Worker; return *instance; } // Separate: it may wait for a cover to download.
paint::Bitmap collect(paint::Bitmap& from) { std::lock_guard lock(mutex); return std::exchange(from, {}); }

Picture picture(UnityEngine::Transform* parent, const char* name) {
    auto* object = UnityEngine::GameObject::New_ctor(name);
    auto image = object->AddComponent<UnityEngine::UI::RawImage*>();
    image->set_material(BSML::Helpers::GetUINoGlowMat());
    image->set_raycastTarget(false);
    auto rect = image->get_rectTransform();
    rect->SetParent(parent, false);
    rect->set_anchorMin({0, 0});
    rect->set_anchorMax({0, 0});
    rect->set_pivot({0, 0});
    return image;
}
void put(Picture image, float x, float y, float width, float height) {
    image->get_rectTransform()->set_anchoredPosition({x, y});
    image->get_rectTransform()->set_sizeDelta({width, height});
}
void replace(Picture image, UnityEngine::Texture* texture) {
    if (auto old = image->get_texture(); old && image->get_name() != "back") UnityEngine::Object::Destroy(old.ptr());
    image->set_texture(texture);
}
void paintLayer(UnityEngine::GameObject* root, int layer) {
    for (auto each : root->GetComponentsInChildren<UnityEngine::Transform*>(true)) each->get_gameObject()->set_layer(layer);
}
// Facing the head of someone standing in the middle.
void locate(UnityEngine::Transform* transform, const Place& place, float units) {
    transform->set_position({place.x, place.y, place.z});
    transform->set_rotation(UnityEngine::Quaternion::LookRotation(Vector3{place.x, place.y - 1.6f, place.z}, Vector3{0, 1, 0}));
    const float scale = place.width / units;
    transform->set_localScale({scale, scale, scale});
}
bool same(const Place& a, const Place& b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.width == b.width; }

// With such a screen, the menu pointer stops on it and does not press what is behind.
BSML::FloatingScreen* createScreen(float width, float height) {
    auto* screen = BSML::FloatingScreen::CreateFloatingScreen({width, height}, false, {0, 0, 0}, UnityEngine::Quaternion::get_identity(), 0, false);
    UnityEngine::Object::DontDestroyOnLoad(screen->get_gameObject().ptr());
    return screen;
}
Picture fill(BSML::FloatingScreen* screen, const char* name) {
    auto image = picture(screen->get_transform(), name);
    image->set_raycastTarget(true);
    image->get_rectTransform()->set_anchorMax({1, 1});
    image->get_rectTransform()->set_sizeDelta({0, 0});
    return image;
}

// ---- Controllers ----

using Controller = UnityW<GlobalNamespace::VRController>;
struct Hands {
    std::vector<Controller> all;
    float search = 0;
    std::array<bool, 2> held{}, pressed{}; // Grip button: left and right.
} hands;
std::size_t sideOf(GlobalNamespace::VRController* controller) { return controller->get_node() == UnityEngine::XR::XRNode::LeftHand ? 0 : 1; }

// The game's ray does not start at the raw controller, but at this point, which carries its position and tilt
// adjustment.
UnityEngine::Transform* pointer(Controller controller) {
    auto anchor = controller->get_viewAnchorTransform();
    return anchor ? anchor.ptr() : controller->get_transform().ptr();
}

void tickHands(float seconds, bool interactive) {
    // Each screen has its controllers. Finding them walks the scene: only when the ones there are no longer valid.
    hands.search -= seconds;
    const bool lost = hands.all.empty() || std::any_of(hands.all.begin(), hands.all.end(), [](auto& each) { return !each || !each->get_isActiveAndEnabled(); });
    if (lost && hands.search <= 0) {
        hands.search = 1;
        hands.all.clear();
        for (auto each : UnityEngine::Object::FindObjectsOfType<GlobalNamespace::VRController*>()) if (each->get_isActiveAndEnabled()) hands.all.push_back(each);
    }
    using namespace MetaCore::Input;
    for (const auto side : {Left, Right}) {
        const bool now = interactive && GetPressed(side, Grip);
        hands.pressed[side] = now && !hands.held[side];
        hands.held[side] = now;
    }
}

// Rectangle of a panel that can be aimed at, in its units.
struct Surface { UnityEngine::Transform* transform; float scale, width, height; };
struct Aim { bool on = false, trigger = false; float x = 0, y = 0; Controller by; }; // From the top left.
Aim aim(const Surface& surface) {
    const auto center = surface.transform->get_position(), right = surface.transform->get_right(), up = surface.transform->get_up(), normal = surface.transform->get_forward();
    const auto dot = [](Vector3 a, Vector3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
    Aim result;
    for (auto& controller : hands.all) {
        if (!controller || !controller->get_isActiveAndEnabled()) continue;
        auto* ray = pointer(controller);
        const auto from = ray->get_position(), forward = ray->get_forward();
        const float speed = dot(forward, normal), distance = speed > 0.05f ? dot({center.x - from.x, center.y - from.y, center.z - from.z}, normal) / speed : -1;
        if (distance < 0 || distance > 18) continue;
        const Vector3 at{from.x + forward.x * distance - center.x, from.y + forward.y * distance - center.y, from.z + forward.z * distance - center.z};
        const float x = dot(at, right) / surface.scale, y = -dot(at, up) / surface.scale;
        if (std::fabs(x) > surface.width / 2 || std::fabs(y) > surface.height / 2) continue;
        const bool pressed = controller->get_triggerValue() > 0.6f;
        if (!result.on || pressed) result = {true, pressed, x + surface.width / 2, y + surface.height / 2, controller};
    }
    return result;
}

// With the grip button, the panel aimed at stays in your hand until released.
enum class Target { None, Chat, Corner, Board };
struct Grab { Target target = Target::None; Controller by; Vector3 local; } grab;
bool drag(Target target, Aim& aimed, Place& place, float seconds) {
    using UnityEngine::Quaternion;
    if (grab.target == Target::None && aimed.on && hands.pressed[sideOf(aimed.by.ptr())]) {
        auto* ray = pointer(aimed.by);
        const auto from = ray->get_position();
        grab = {target, aimed.by, Quaternion::op_Multiply(Quaternion::Inverse(ray->get_rotation()), Vector3{place.x - from.x, place.y - from.y, place.z - from.z})};
    }
    if (grab.target != target) return false;
    const bool lost = !grab.by || !grab.by->get_isActiveAndEnabled();
    if (lost || !hands.held[sideOf(grab.by.ptr())]) {
        grab = {};
        app::save();
        menu::syncPlaces();
        return false;
    }
    // The thumbstick brings it closer or moves it away.
    const float push = MetaCore::Input::GetThumbstick(sideOf(grab.by.ptr()) == 0 ? MetaCore::Input::Left : MetaCore::Input::Right).y;
    if (std::fabs(push) > 0.3f) grab.local.z = std::clamp(grab.local.z * (1 + push * seconds), 0.5f, 14.f);
    auto* ray = pointer(grab.by);
    const auto from = ray->get_position(), offset = Quaternion::op_Multiply(ray->get_rotation(), grab.local);
    const float x = std::clamp(from.x + offset.x, -9.f, 9.f), y = std::clamp(from.y + offset.y, 0.2f, 9.f), z = std::clamp(from.z + offset.z, -9.f, 14.f);
    if (std::hypot(x, z) > 0.6f) { place.x = x; place.y = y; place.z = z; } // Not on top of yourself.
    return true;
}

// ---- Chat ----

void createChat() {
    auto pending = std::move(chat.pending);
    chat = {};
    chat.pending = std::move(pending);
    chat.root = createScreen(cards::chatWidth, cards::chatWidth);
    chat.back = picture(chat.root->get_transform(), "back");
    chat.back->set_raycastTarget(true);
    chat.header = picture(chat.root->get_transform(), "header");
    chat.header->get_gameObject()->SetActive(false);
}
void drop(std::deque<Item>::iterator item) {
    if (item->image) { replace(item->image, nullptr); UnityEngine::Object::Destroy(item->image->get_gameObject().ptr()); }
}
void apply(feed::Change& change) {
    using Type = feed::Change::Type;
    chat.dirty = true;
    if (change.type == Type::Add) {
        if (!change.image) return;
        Item item{change.id, change.authorId, picture(chat.root->get_transform(), "message"), cards::chatWidth * static_cast<float>(change.image.height) / static_cast<float>(change.image.width)};
        item.image->set_texture(upload(change.image));
        item.image->get_gameObject()->set_layer(chat.layer);
        chat.scroll += item.height;
        chat.items.push_front(std::move(item));
        return;
    }
    for (auto item = chat.items.begin(); item != chat.items.end();) {
        const bool gone = change.type == Type::Clear || (change.type == Type::Remove ? !change.id.empty() && item->id == change.id : !change.authorId.empty() && item->authorId == change.authorId);
        if (!gone) { ++item; continue; }
        drop(item);
        item = chat.items.erase(item);
    }
    chat.scroll = 0;
}
void arrange() {
    const float view = chat.height - chat.headerHeight - 4;
    float bottom = 4 - chat.scroll;
    for (auto item = chat.items.begin(); item != chat.items.end(); ++item) {
        // What peeks halfway at the top or bottom is clipped with the texture itself.
        const float low = std::max(bottom, 4.f), high = std::min(bottom + item->height, view);
        const bool visible = high - low > 0.5f;
        item->image->get_gameObject()->SetActive(visible);
        if (visible) {
            put(item->image, 0, low, cards::chatWidth, high - low);
            item->image->set_uvRect({0, (low - bottom) / item->height, 1, (high - low) / item->height});
        }
        bottom += item->height;
        if (bottom < view) continue;
        for (auto old = std::next(item); old != chat.items.end(); ++old) drop(old); // They will not be seen again.
        chat.items.erase(std::next(item), chat.items.end());
        break;
    }
}

void tickChat(float seconds, bool playing, bool live, bool interactive) {
    auto& settings = app::settings();
    const bool inGame = playing || (sampling && sampleInGame);
    const bool visible = sampling || (live && settings.chat.enabled && (playing ? settings.chat.inGame : settings.chat.inMenu));
    for (auto& change : feed::take()) chat.pending.push_back(std::move(change));
    if (!visible) {
        if (grab.target == Target::Chat) grab = {};
        chat.lock.reset();
        if (chat.root && chat.root->get_gameObject()->get_activeSelf()) chat.root->get_gameObject()->SetActive(false);
        while (chat.pending.size() > 25) chat.pending.pop_front();
        if (!live && chat.root && !chat.items.empty()) { feed::Change clear{feed::Change::Type::Clear, {}, {}, {}}; apply(clear); }
        return;
    }
    if (!chat.root) createChat();
    if (!chat.root->get_gameObject()->get_activeSelf()) chat.root->get_gameObject()->SetActive(true);
    const int layer = scene_camera::panelLayer(app::cameraMode() != CameraMode::Headset && settings.camera.hidePanels);
    if (layer != chat.layer) { chat.layer = layer; paintLayer(chat.root->get_gameObject().ptr(), layer); }

    auto& place = inGame ? settings.chat.game : settings.chat.menu;
    const float height = cards::chatWidth * settings.chat.height;
    Aim aimed;
    bool held = false, over = false;
    if (chat.height > 0) {
        aimed = aim({chat.root->get_transform(), chat.place.width / cards::chatWidth, cards::chatWidth, chat.height});
        held = drag(Target::Chat, aimed, place, seconds);
        const bool pointing = held ? chat.lock.state() == quick::FocusLock::State::Unlocked : aimed.on && !window.open; // Moving it does not unlock it.
        over = pointing && !held && settings.requests.enabled && board::openButton(settings.chat.textScale).contains(aimed.x, aimed.y);
        const auto result = chat.lock.update(seconds, settings.quick.unlockSeconds, pointing, over ? quick::Button::Requests : quick::Button::None, aimed.trigger);
        if (result.pressed == quick::Button::Requests) { window.open = window.trigger = window.dirty = true; window.away = 0; }
    }
    const bool unlocked = chat.lock.state() == quick::FocusLock::State::Unlocked;
    if (!same(place, chat.place)) { chat.place = place; locate(chat.root->get_transform(), place, cards::chatWidth); }
    if (height != chat.height || settings.chat.textScale != chat.textScale) {
        chat.height = height;
        chat.textScale = settings.chat.textScale;
        chat.headerHeight = board::chatHeader * board::headerScale(chat.textScale);
        chat.dirty = true;
        chat.shown.reset();
        chat.root->set_ScreenSize({cards::chatWidth, height});
        put(chat.back, 0, 0, cards::chatWidth, height);
        put(chat.header, 0, height - chat.headerHeight, cards::chatWidth, chat.headerHeight);
    }
    // Lighter while it can be moved or is being moved.
    const float light = held ? 0.22f : aimed.on && (interactive || unlocked) ? 0.12f : 0.06f;
    chat.back->set_color({light, light, light, settings.chat.opacity});
    auto header = feed::header();
    header.button = settings.requests.enabled;
    header.requests = header.button ? requests::waiting() : 0;
    header.over = over && unlocked;
    header.focus = !header.button ? 0 : unlocked ? 20 : static_cast<int>(chat.lock.progress(settings.quick.unlockSeconds) * 20);
    if (!chat.shown || header != *chat.shown) {
        chat.shown = header;
        headerPainter().post([header, scale = chat.textScale] { auto bitmap = cards::header(header, 2, scale); std::lock_guard lock(mutex); readyHeader = std::move(bitmap); }, 1);
    }
    if (const auto bitmap = collect(readyHeader)) { replace(chat.header, upload(bitmap)); chat.header->get_gameObject()->SetActive(true); }
    // One texture per frame: not even an avalanche of messages is noticed.
    if (!chat.pending.empty()) { apply(chat.pending.front()); chat.pending.pop_front(); }
    if (chat.scroll > 0) {
        chat.scroll = chat.scroll < 0.5f ? 0 : chat.scroll * std::exp(-seconds * 14);
        chat.dirty = true;
    }
    if (chat.dirty) { chat.dirty = false; arrange(); }
}

// ---- Requests ----

void act(board::Hit hit) {
    using board::Action;
    auto& settings = app::settings();
    window.dirty = true;
    const auto confirming = std::exchange(window.confirm, {});
    switch (hit.action) {
        case Action::None: return;
        case Action::Close: window.open = false; return;
        case Action::Open: settings.requests.open = !settings.requests.open; return app::save();
        case Action::Queue: case Action::Saved: window.showSaved = hit.action == Action::Saved; window.page = 0; return;
        case Action::Previous: --window.page; return;
        case Action::Next: ++window.page; return;
        default: break;
    }
    if (hit.row < 0 || hit.row >= static_cast<int>(window.state.items.size())) return;
    const auto item = window.state.items[static_cast<std::size_t>(hit.row)];
    const auto& key = item.song.key;
    if (hit.action == Action::Keep) requests::keep(key, !item.saved);
    else if (hit.action == Action::Remove) requests::ignore(key);
    else if (hit.action == Action::Block) {
        if (confirming == key) requests::block(key, true);
        else { window.confirm = key; window.confirming = 3; }
    } else if (item.state != requests::State::Ready) requests::accept(key);
    else if (app::playing()) { window.open = false; feed::notice("Leave the level to play " + item.song.name); }
    else { window.open = false; songs::play(item.song.hash, key, item.saved); }
}

// In the middle of a song, not in front of the notes: it goes where the chat is, not below it and stuck to its
// header if it fits.
Place boardInGame(const Settings& settings) {
    auto place = settings.chat.game;
    place.y += place.width * std::fabs(board::height / board::width - settings.chat.height) / 2;
    place.x *= 0.97f; place.z *= 0.97f; // In front of the chat.
    return place;
}

void tickBoard(float seconds, bool interactive) {
    if (window.open && window.interactive && !interactive) window.open = false; // Starts or continues the song.
    window.interactive = interactive;
    if (!window.open) {
        if (grab.target == Target::Board) grab = {};
        if (window.screen && window.screen->get_gameObject()->get_activeSelf()) window.screen->get_gameObject()->SetActive(false);
        return;
    }
    auto& settings = app::settings();
    if (!window.screen) {
        window.screen = createScreen(board::width, board::height);
        window.image = fill(window.screen.ptr(), "board");
        window.image->set_color({0.06f, 0.06f, 0.06f, 0.95f}); // Until the drawing arrives.
        window.layer = -1;
        window.place = {0, 0, 0, 0};
    }
    if (!window.screen->get_gameObject()->get_activeSelf()) window.screen->get_gameObject()->SetActive(true);
    const int layer = scene_camera::panelLayer(app::cameraMode() != CameraMode::Headset && settings.camera.hidePanels);
    if (layer != window.layer) { window.layer = layer; paintLayer(window.screen->get_gameObject().ptr(), layer); }
    if (const auto target = interactive ? settings.requests.board : boardInGame(settings); !same(target, window.place)) { window.place = target; locate(window.screen->get_transform(), window.place, board::width); }

    auto aimed = aim({window.screen->get_transform(), window.place.width / board::width, board::width, board::height});
    const bool held = drag(Target::Board, aimed, settings.requests.board, seconds);
    window.away = interactive || aimed.on ? 0 : window.away + seconds;
    if (window.away > 4) window.open = false; // While playing it does not stay open if you are not looking at it.
    const auto over = aimed.on && !held ? board::hit(aimed.x, aimed.y) : board::Hit{};
    if (over != window.state.over) window.dirty = true;
    if (aimed.trigger && !window.trigger) act(over);
    window.trigger = aimed.on ? aimed.trigger : true; // Entering with the trigger already held presses nothing.
    if (!window.confirm.empty() && (window.confirming -= seconds) <= 0) { window.confirm.clear(); window.dirty = true; }
    if (window.seen != requests::version() || window.noted != songs::version()) { window.seen = requests::version(); window.noted = songs::version(); window.dirty = true; }
    if (std::exchange(window.dirty, false) && window.open) {
        cards::Board state;
        std::vector<requests::Request> shown;
        for (auto& item : requests::list()) {
            ++(item.saved ? state.saved : state.queue);
            if (item.saved == window.showSaved) shown.push_back(std::move(item));
        }
        state.pages = std::max(1, (static_cast<int>(shown.size()) + board::rows - 1) / board::rows);
        state.page = window.page = std::clamp(window.page, 0, state.pages - 1);
        for (auto i = static_cast<std::size_t>(state.page * board::rows); i < shown.size() && state.items.size() < static_cast<std::size_t>(board::rows); ++i) state.items.push_back(std::move(shown[i]));
        state.showSaved = window.showSaved;
        state.open = settings.requests.open;
        state.note = songs::note();
        state.confirm = window.confirm;
        state.over = over;
        window.state = state;
        boardPainter().post([state = std::move(state)] { auto bitmap = cards::requestBoard(state, 2.4f); std::lock_guard lock(mutex); readyBoard = std::move(bitmap); }, 1);
    }
    if (const auto bitmap = collect(readyBoard)) { replace(window.image, upload(bitmap)); window.image->set_color({1, 1, 1, 1}); }
}

// ---- Quick panel ----

void press(quick::Button button) {
    auto& settings = app::settings();
    using quick::Button;
    switch (button) {
        case Button::Microphone: app::muteMicrophone(app::microphoneOpen()); return;
        case Button::Chat: settings.chat.enabled = !settings.chat.enabled; break;
        case Button::Speech: settings.speech.enabled = !settings.speech.enabled; break;
        case Button::Requests: settings.requests.open = !settings.requests.open; break;
        case Button::Camera:
            if (app::playing() && !settings.camera.inGame) return feed::notice("While playing only \"What you see\" is streamed, to save performance");
            settings.camera.mode = static_cast<CameraMode>((static_cast<int>(settings.camera.mode) + 1) % 3); break;
        case Button::Stop: app::stop(); return;
        case Button::Count: return;
    }
    app::save();
}

void createCorner() {
    corner = {};
    corner.screen = createScreen(quick::chipSize, quick::chipSize);
    corner.image = fill(corner.screen.ptr(), "panel");
}

void tickCorner(float seconds, bool live) {
    auto& settings = app::settings();
    if (!live || !settings.quick.enabled) {
        if (corner.screen && corner.screen->get_gameObject()->get_activeSelf()) { corner.screen->get_gameObject()->SetActive(false); corner.lock.reset(); }
        return;
    }
    if (!corner.screen) createCorner();
    if (!corner.screen->get_gameObject()->get_activeSelf()) corner.screen->get_gameObject()->SetActive(true);
    const int layer = scene_camera::panelLayer(app::cameraMode() != CameraMode::Headset && settings.camera.hidePanels);
    if (layer != corner.layer) { corner.layer = layer; paintLayer(corner.screen->get_gameObject().ptr(), layer); }
    if (!same(settings.quick.place, corner.place)) { corner.place = settings.quick.place; locate(corner.screen->get_transform(), corner.place, quick::panelWidth); }

    // Here `x` and `y` always count from the corner of the open panel.
    const float width = corner.open ? quick::panelWidth : quick::chipSize, height = corner.open ? quick::panelHeight : quick::chipSize;
    auto aimed = aim({corner.screen->get_transform(), corner.place.width / quick::panelWidth, width, height});
    if (drag(Target::Corner, aimed, settings.quick.place, seconds)) aimed.on = corner.open; // Moving it does not unlock it.
    const auto over = aimed.on && corner.open ? quick::hit(aimed.x, aimed.y) : quick::Button::None;
    const auto result = corner.lock.update(seconds, settings.quick.unlockSeconds, aimed.on, over, aimed.trigger);
    if (result.pressed != quick::Button::None) press(result.pressed);
    const bool open = corner.lock.state() == quick::FocusLock::State::Unlocked;

    const auto status = app::status();
    using State = Broadcaster::State;
    cards::Quick state{app::microphoneOpen(), settings.chat.enabled, settings.speech.enabled, settings.requests.enabled && settings.requests.open, status.state == State::Live,
        static_cast<int>(app::cameraMode()), requests::waiting(), open ? 0 : static_cast<int>(corner.lock.progress(settings.quick.unlockSeconds) * 20),
        static_cast<int>(corner.lock.stopping() * 20), over, status.state == State::Live ? elapsed(status.seconds) : "..."};
    if (!corner.painted || state != *corner.painted || open != corner.paintedOpen) {
        corner.painted = state;
        corner.paintedOpen = open;
        painter().post([state, open] {
            auto bitmap = open ? cards::panel(state, 1.6f) : cards::chip(state, 2);
            std::lock_guard lock(mutex);
            ready = std::move(bitmap);
            readyOpen = open;
        }, 1);
    }
    std::unique_lock lock(mutex);
    if (!ready) return;
    const auto bitmap = std::exchange(ready, {});
    const bool shape = readyOpen;
    lock.unlock();
    replace(corner.image, upload(bitmap));
    if (shape == corner.open) return;
    corner.open = shape;
    corner.screen->set_ScreenSize(shape ? UnityEngine::Vector2{quick::panelWidth, quick::panelHeight} : UnityEngine::Vector2{quick::chipSize, quick::chipSize});
}

// ---- Stopped stream notice ----

// Shows where the chat is placed: a spot that no longer gets in the way.
void tickAlarm(float seconds, bool playing, bool live) {
    if (const auto bitmap = collect(readyAlarm)) {
        if (!warning.screen) {
            warning = {};
            warning.screen = createScreen(cards::chatWidth, cards::chatWidth);
            auto back = picture(warning.screen->get_transform(), "back");
            warning.image = picture(warning.screen->get_transform(), "alarm");
            for (auto each : {back, warning.image}) {
                each->get_rectTransform()->set_anchorMax({1, 1});
                each->get_rectTransform()->set_sizeDelta({0, 0});
            }
            back->set_color({0.25f, 0.02f, 0.02f, 0.92f});
        }
        auto& settings = app::settings();
        replace(warning.image, upload(bitmap));
        warning.screen->set_ScreenSize({cards::chatWidth, cards::chatWidth * static_cast<float>(bitmap.height) / static_cast<float>(bitmap.width)});
        locate(warning.screen->get_transform(), playing ? settings.chat.game : settings.chat.menu, cards::chatWidth);
        warning.screen->get_gameObject()->SetActive(true);
        const int layer = scene_camera::panelLayer(app::cameraMode() != CameraMode::Headset && settings.camera.hidePanels);
        if (layer != warning.layer) { warning.layer = layer; paintLayer(warning.screen->get_gameObject().ptr(), layer); }
        warning.left = 12;
        warning.live = live;
    }
    if (warning.left <= 0) return;
    warning.left -= seconds;
    // If another broadcast starts meanwhile, it is no longer relevant.
    if (((live && !warning.live) || warning.left <= 0) && warning.screen) {
        warning.left = 0;
        warning.screen->get_gameObject()->SetActive(false);
    }
}

}

UnityEngine::Texture2D* upload(const paint::Bitmap& bitmap) {
    if (!bitmap) return nullptr;
    auto* texture = UnityEngine::Texture2D::New_ctor(bitmap.width, bitmap.height, UnityEngine::TextureFormat::RGBA32, true);
    texture->LoadRawTextureData(System::IntPtr(const_cast<std::uint8_t*>(bitmap.pixels.data())), static_cast<int>(bitmap.pixels.size()));
    texture->set_wrapMode(UnityEngine::TextureWrapMode::Clamp);
    texture->set_filterMode(UnityEngine::FilterMode::Trilinear);
    // Make it pick a sharper reduction: otherwise small text comes out blurry.
    static const auto sharpen = reinterpret_cast<void (*)(UnityEngine::Texture2D*, float)>(il2cpp_functions::resolve_icall("UnityEngine.Texture::set_mipMapBias"));
    if (sharpen) sharpen(texture, -0.6f);
    texture->Apply(false, true); // It already brings its reductions, and there is no need to keep a copy.
    return texture;
}

void showSample(bool shown, bool asInGame) {
    if (shown && !sampling) feed::sample();
    sampling = shown;
    sampleInGame = asInGame;
}

void alarm(const std::string& text) {
    painter().post([text, scale = app::settings().chat.textScale] {
        auto bitmap = cards::notice(text, 2, scale, true);
        std::lock_guard lock(mutex);
        readyAlarm = std::move(bitmap);
    });
}

void tick() {
    const float seconds = UnityEngine::Time::get_unscaledDeltaTime();
    const bool live = app::live();
    const bool playing = app::playing(), interactive = !playing || app::paused(); // With the sabers in your hands the chat is neither moved nor pressed.
    if (live || sampling || window.open) tickHands(seconds, interactive);
    tickChat(seconds, playing, live, interactive);
    tickBoard(seconds, interactive);
    tickCorner(seconds, live);
    tickAlarm(seconds, playing, live);
}

void forget() {
    chat = {};
    corner = {};
    window = {};
    hands = {};
    grab = {};
    warning = {};
    sampling = false;
}

}
