// Mod start-up: loads the settings, registers the menu and keeps the broadcast up to date.
#include "app.hpp"
#include "eye_preview.hpp"
#include "java_net.hpp"
#include "log.hpp"
#include "menu.hpp"
#include "overlay.hpp"
#include "scene_camera.hpp"
#include "ticker.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "custom-types/shared/register.hpp"
#include "metacore/shared/events.hpp"
#include "scotland2/shared/modloader.h"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"

DEFINE_TYPE(QuestBroadcast, Ticker);

void QuestBroadcast::Ticker::LateUpdate() {
    try { broadcast::app::frame(); }
    catch (const std::exception& e) {
        LOG_ERROR("Panels or camera: %s", e.what());
        set_enabled(false); // Better without panels than with the error every frame. tick() tries again.
    }
}

namespace {
UnityW<QuestBroadcast::Ticker> ticker;
int failures = 0;

void forget() {
    ticker = nullptr;
    broadcast::app::setPlaying(false);
    broadcast::overlay::forget();
    broadcast::scene_camera::forget();
    broadcast::eye_preview::forget();
    broadcast::menu::forget();
}
void keepTicker() {
    if (!ticker) {
        auto* object = UnityEngine::GameObject::New_ctor("QuestBroadcast");
        UnityEngine::Object::DontDestroyOnLoad(object);
        ticker = object->AddComponent<QuestBroadcast::Ticker*>();
    } else if (!ticker->get_enabled() && ++failures % 40 == 0 && failures <= 200) ticker->set_enabled(true);
}
void tick() {
    BSML::MainThreadScheduler::ScheduleAfterTime(0.25f, tick);
    try {
        keepTicker();
        broadcast::app::tick();
        broadcast::menu::tick();
    } catch (const std::exception& e) { LOG_ERROR("Error on the main thread: %s", e.what()); }
}
}

extern "C" __attribute__((visibility("default"))) void setup(CModInfo* info) noexcept { *info = CModInfo{"quest-broadcast", MOD_VERSION, 0}; }

extern "C" __attribute__((visibility("default"))) void late_load() noexcept {
    try {
        il2cpp_functions::Init();
        custom_types::Register::AutoRegister();
        broadcast::java::setVm(modloader_jvm);
        broadcast::app::initialize();
        BSML::Init();
        broadcast::menu::initialize();
        MetaCore::Events::AddCallback(MetaCore::Events::SoftRestart, forget);
        MetaCore::Events::AddCallback(MetaCore::Events::GameplaySceneStarted, [] { broadcast::app::setPlaying(true); });
        MetaCore::Events::AddCallback(MetaCore::Events::GameplaySceneEnded, [] { broadcast::app::setPlaying(false); });
        MetaCore::Events::AddCallback(MetaCore::Events::MapPaused, [] { broadcast::app::setPaused(true); });
        MetaCore::Events::AddCallback(MetaCore::Events::MapUnpaused, [] { broadcast::app::setPaused(false); });
        BSML::MainThreadScheduler::ScheduleNextFrame(tick);
        LOG_INFO("Quest Broadcast %s ready", MOD_VERSION);
    } catch (const std::exception& e) { LOG_ERROR("Could not start: %s", e.what()); }
}
