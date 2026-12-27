#include "quest_audio_lifecycle.hpp"
#include "quest_opus.hpp"
#include "active_time_clock.hpp"
#include "custom-types/shared/macros.hpp"
#include "UnityEngine/MonoBehaviour.hpp"
#include "UnityEngine/Application.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "paper2_scotland2/shared/logger.hpp"

DECLARE_CLASS_CODEGEN(Qmc, AudioLifecycle, UnityEngine::MonoBehaviour) {
    DECLARE_DEFAULT_CTOR();
    DECLARE_INSTANCE_METHOD(void, Awake);
    DECLARE_INSTANCE_METHOD(void, Update);
    DECLARE_INSTANCE_METHOD(void, OnApplicationFocus, bool focused);
    DECLARE_INSTANCE_METHOD(void, OnApplicationPause, bool paused);
    DECLARE_INSTANCE_METHOD(void, OnDestroy);
};
DEFINE_TYPE(Qmc, AudioLifecycle);

namespace {
qmc::ActiveTimeClock activeClock;
UnityW<UnityEngine::GameObject> observer;
constexpr auto logger = Paper::ConstLoggerContext("QuestMapCompressor_Opus");
}

void Qmc::AudioLifecycle::Awake() {
    activeClock.setPaused(false);
    activeClock.setFocused(UnityEngine::Application::get_isFocused());
    logger.info("Audio wait lifecycle observer initialized; active={}", activeClock.active());
}
void Qmc::AudioLifecycle::OnApplicationFocus(bool focused) {
    if (activeClock.setFocused(focused)) logger.info("Audio wait lifecycle focus={}", focused);
}
void Qmc::AudioLifecycle::OnApplicationPause(bool paused) {
    if (activeClock.setPaused(paused)) logger.info("Audio wait lifecycle paused={}", paused);
}
void Qmc::AudioLifecycle::OnDestroy() {
    activeClock.setPaused(true);
}
void Qmc::AudioLifecycle::Update() {
    static auto next = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if(now < next) return;
    next = now + std::chrono::seconds(1);
    try {qmc::quest::collectOpusClips();}
    catch(const std::exception& error) {logger.error("Opus clip maintenance failed: {}",error.what());}
}

namespace qmc::quest {
void ensureAudioLifecycle() {
    if (observer) return;
    observer = UnityEngine::GameObject::New_ctor("QMC Audio Lifecycle");
    UnityEngine::Object::DontDestroyOnLoad(observer);
    observer->AddComponent<Qmc::AudioLifecycle*>();
}
std::chrono::steady_clock::time_point activeAudioTime() { return activeClock.now(); }
bool audioApplicationActive() { return activeClock.active(); }
}
