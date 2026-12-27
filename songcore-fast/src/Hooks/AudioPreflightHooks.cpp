#include "hooking.hpp"
#include "logging.hpp"
#include "tasks.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "bsml/shared/Helpers/delegates.hpp"
#include "GlobalNamespace/AudioClipAsyncLoader.hpp"
#include "GlobalNamespace/BeatmapLevel.hpp"
#include "GlobalNamespace/GameScenesManager.hpp"
#include "GlobalNamespace/GameplayCoreSceneSetupData.hpp"
#include "GlobalNamespace/IBeatmapLevelData.hpp"
#include "GlobalNamespace/IFilePathSongAudioClipProvider.hpp"
#include "GlobalNamespace/IReferenceCountingCache_2.hpp"
#include "GlobalNamespace/MainFlowCoordinator.hpp"
#include "GlobalNamespace/SimpleDialogPromptViewController.hpp"
#include "GlobalNamespace/StandardLevelScenesTransitionSetupDataSO.hpp"
#include "HMUI/FlowCoordinator.hpp"
#include "HMUI/ViewController.hpp"
#include "System/AggregateException.hpp"
#include "System/Threading/Tasks/Task.hpp"
#include "UnityEngine/Application.hpp"
#include "UnityEngine/AudioClip.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/SceneManagement/SceneManager.hpp"
#include "UnityEngine/SceneManagement/Scene.hpp"
#include "UnityEngine/UI/Button.hpp"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

// 1.40.8 WaitUntilTaskCompleted logs failed preparation tasks but still activates
// GameCore. Prepare the *same* core task in the menu, then reuse it exactly once.
// Do not port this gate to versions which reset AudioSettings after preparation.
namespace {
using namespace GlobalNamespace;
using ManagedTask = System::Threading::Tasks::Task;
using ClipTask = System::Threading::Tasks::Task_1<UnityW<UnityEngine::AudioClip>>;
struct Root {
    using Handle = decltype(il2cpp_functions::gchandle_new(nullptr, false));
    Handle handle = 0;
    Root() = default;
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
    ~Root() { if (handle) il2cpp_functions::gchandle_free(handle); }
    template<class T> void set(T* value) {
        // Retain the replacement before releasing the old root. The caller can
        // receive the same already-completed Task from the preflight hook.
        const auto replacement = value ? il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(value), false) : 0;
        if (value && !replacement) throw std::runtime_error("Audio preflight could not retain managed state");
        if (handle) il2cpp_functions::gchandle_free(handle);
        handle = replacement;
    }
    template<class T> T* get() const { return handle ? reinterpret_cast<T*>(il2cpp_functions::gchandle_get_target(handle)) : nullptr; }
};
struct Pending {
    Root manager, setup, core, task, flow, dialog, button, afterDuration, finished, audioLoader, audioTask, audioPath, previousDialogAction;
    std::function<void()> resume;
    std::mutex audioMutex;
    std::vector<bool> previousButtonStates;
    bool dialogVisible = false, cancelled = false, failed = false, closing = false;
    bool uiStateCaptured = false, previousBackButton = false;
    bool starting = false, taskReused = false, audioAcquired = false, audioReleased = false;
    std::atomic_bool handedToGame{false};
    int audioCacheKey = 0;
};
// NDK r27 does not provide atomic<shared_ptr>; its standard shared_ptr atomic
// operations still provide the required publication/retention semantics.
struct SharedPending {
    std::shared_ptr<Pending> value;
    std::shared_ptr<Pending> load() const { return std::atomic_load(&value); }
    void store(std::shared_ptr<Pending> next) { std::atomic_store(&value, std::move(next)); }
} pending;
constexpr auto audioGuardLogger = Paper::ConstLoggerContext("SongCore_AudioPreflight");

template<class T> bool alive(T* value) { return value && bool(UnityW<T>(value)); }
void poll(std::weak_ptr<Pending> weak);

void restoreUi(Pending& work) {
    if (!work.uiStateCaptured) return;
    work.uiStateCaptured = false;
    auto flow = work.flow.get<HMUI::FlowCoordinator>();
    if (alive(flow)) flow->set_showBackButton(work.previousBackButton);
    auto dialog = work.dialog.get<SimpleDialogPromptViewController>();
    if (!alive(dialog)) return;
    dialog->_didFinishAction = work.previousDialogAction.get<System::Action_1<int>>();
    for (int i = 0; i < dialog->_buttons.size() && i < work.previousButtonStates.size(); ++i)
        if (auto button = dialog->_buttons[i]) button->set_interactable(work.previousButtonStates[i]);
}

bool releaseFailedAudio(Pending& work) {
    std::lock_guard lock(work.audioMutex);
    if (!work.audioAcquired || work.audioReleased || work.handedToGame) return true;
    auto loader = work.audioLoader.get<AudioClipAsyncLoader>();
    auto task = work.audioTask.get<ClipTask>();
    if (task && !task->get_IsCompleted()) return false;
    ClipTask* cached = nullptr;
    if (!loader || !loader->_cache || !task || !loader->_cache->TryGet(work.audioCacheKey, byref(cached)) || cached != task) {
        audioGuardLogger.warn("Prepared audio cache entry changed; refusing to release another request's reference");
        work.audioReleased = true;
        return true;
    }
    work.audioReleased = true;
    // Unload is async void: its GetResult rethrows fault/cancellation outside
    // our catch. Balance this exact reference directly when no clip exists;
    // remaining preview references remain owned by their respective callers.
    if (task->get_IsCanceled() || task->get_IsFaulted() || !task->get_Result()) {
        loader->_cache->RemoveReference(work.audioCacheKey);
    } else {
        loader->Unload(StringW(work.audioPath.get<Il2CppString>()));
    }
    return true;
}

void dismiss(const std::shared_ptr<Pending>& work, std::function<void()> after = {}) {
    auto flow = work->flow.get<HMUI::FlowCoordinator>();
    auto dialog = work->dialog.get<SimpleDialogPromptViewController>();
    if (work->dialogVisible && alive(flow) && alive(dialog)) {
        work->dialogVisible = false;
        auto done = BSML::MakeSystemAction([work, after = std::move(after)] {
            restoreUi(*work);
            if (after) after();
        });
        flow->DismissViewController(dialog, HMUI::ViewController::AnimationDirection::Horizontal, done, true);
    } else {
        restoreUi(*work);
        if (after) after();
    }
}

void finishCancelled(const std::shared_ptr<Pending>& work) {
    if (work->closing) return;
    if (!releaseFailedAudio(*work)) return;
    work->closing = true;
    dismiss(work, [work] { if (pending.load() == work) pending.store({}); });
}

void showCancelling(const std::shared_ptr<Pending>& work) {
    auto dialog = work->dialog.get<SimpleDialogPromptViewController>();
    if (!alive(dialog)) return;
    dialog->Init("Cancelling song start", "Waiting for song preparation to finish safely...", "Please wait", work->button.get<System::Action_1<int>>());
    for (auto button : dialog->_buttons) if (button) button->set_interactable(false);
}

void show(const std::shared_ptr<Pending>& work, bool failure) {
    auto flow = work->flow.get<HMUI::FlowCoordinator>();
    auto dialog = work->dialog.get<SimpleDialogPromptViewController>();
    if (!alive(flow) || !alive(dialog)) throw std::runtime_error("Song audio error dialog is unavailable");
    if (!work->dialogVisible && !work->uiStateCaptured) {
        // This shared native dialog must not replace another caller's live
        // prompt. Restore its callbacks/buttons and the flow's Back state.
        if (!flow->get_isActivated() || flow->get_isInTransition() || dialog->get_isActivated() || dialog->get_isInTransition())
            throw std::runtime_error("Menu is not ready to present song preparation");
        work->previousBackButton = flow->get_showBackButton();
        work->previousButtonStates.clear();
        for (auto button : dialog->_buttons) work->previousButtonStates.push_back(button && button->get_interactable());
        work->previousDialogAction.set(dialog->_didFinishAction);
        work->uiStateCaptured = true;
        flow->set_showBackButton(false);
    }
    const std::weak_ptr<Pending> weak = work;
    auto action = BSML::MakeSystemAction<int>(std::function<void(int)>([weak](int) {
        auto work = weak.lock();
        if (!work || pending.load() != work || work->starting || work->handedToGame || work->cancelled || work->closing) return;
        work->cancelled = true;
        auto task = work->task.get<ManagedTask>();
        if (!task || task->get_IsCompleted()) finishCancelled(work);
        else showCancelling(work);
    }));
    work->button.set(action);
    dialog->Init(failure ? "Unable to load song" : "Preparing song",
        failure ? "The song audio or map data could not be loaded. Try again, or select another song. Details were saved in the log."
                : "Loading audio and map data before starting the level...",
        failure ? "OK" : "Cancel", action);
    if (!work->dialogVisible) {
        work->dialogVisible = true;
        flow->PresentViewController(dialog, nullptr, HMUI::ViewController::AnimationDirection::Horizontal, true);
    }
}

void fail(const std::shared_ptr<Pending>& work, const std::string& reason) {
    if (work->failed) return;
    work->failed = true;
    auto core = work->core.get<GameplayCoreSceneSetupData>();
    audioGuardLogger.error("Audio preflight refused gameplay for {}: {}", core && core->beatmapLevel ? std::string(core->beatmapLevel->levelID) : "unknown level", reason);
    releaseFailedAudio(*work);
    if (work->cancelled) { finishCancelled(work); return; }
    show(work, true);
}

void continueIntoGame(const std::shared_ptr<Pending>& work) {
    const std::weak_ptr<Pending> weak = work;
    work->starting = true;
    dismiss(work, [weak] {
        auto work = weak.lock();
        if (!work || pending.load() != work || work->cancelled) return;
        auto manager = work->manager.get<GameScenesManager>();
        auto core = work->core.get<GameplayCoreSceneSetupData>();
        auto setup = work->setup.get<StandardLevelScenesTransitionSetupDataSO>();
        if (!alive(manager) || manager->get_isInTransition() || !alive(setup) || setup->gameplayCoreSceneSetupData != core || !core || !core->songAudioClip ||
            std::string(UnityEngine::SceneManagement::SceneManager::GetActiveScene().get_name()) != "MainMenu") {
            work->starting = false;
            fail(work, "Menu or prepared audio changed before the transition");
            return;
        }
        // Transfer the single audio reference to the original gameplay path.
        // The original task hook below supplies the already completed task.
        work->handedToGame = true;
        work->resume();
    });
}

void poll(std::weak_ptr<Pending> weak) {
    auto work = weak.lock();
    if (!work || pending.load() != work) return;
    try {
        auto task = work->task.get<ManagedTask>();
        if (work->handedToGame) {
            auto manager = work->manager.get<GameScenesManager>();
            if (!alive(manager) || (work->taskReused && !manager->get_isInTransition())) { pending.store({}); return; }
        } else if (!work->starting && !work->closing && (!task || task->get_IsCompleted())) {
            if (work->cancelled) finishCancelled(work);
            else if (work->failed) releaseFailedAudio(*work);
            else if (!task) fail(work, "Preparation did not return a task");
            else if (task->get_IsCanceled()) fail(work, "Preparation was cancelled");
            else if (task->get_IsFaulted()) {
                auto error = task->get_Exception();
                fail(work, error ? std::string(error->ToString()) : "Preparation task faulted");
            } else {
                auto core = work->core.get<GameplayCoreSceneSetupData>();
                auto clip = core ? core->songAudioClip : UnityW<UnityEngine::AudioClip>();
                if (!clip || clip->get_length() <= 0 || clip->get_samples() <= 0)
                    fail(work, "Preparation completed without a live, nonempty audio clip");
                else if (!core->transformedBeatmapData)
                    fail(work, "Preparation completed without transformed beatmap data");
                else continueIntoGame(work);
            }
        }
    } catch (const std::exception& error) {
        audioGuardLogger.error("Audio preflight failed safely in menu: {}", error.what());
        work->cancelled = true;
        auto task = work->task.get<ManagedTask>();
        if (!task || task->get_IsCompleted()) finishCancelled(work);
        else showCancelling(work);
    }
    if (pending.load() == work && !work->closing)
        BSML::MainThreadScheduler::ScheduleNextFrame([weak] { poll(weak); });
}
}

MAKE_AUTO_HOOK_MATCH(AudioPreflight_CoreTask, &GlobalNamespace::GameplayCoreSceneSetupData::LoadTransformedBeatmapDataAsync,
    System::Threading::Tasks::Task*, GlobalNamespace::GameplayCoreSceneSetupData* self) {
    auto work = pending.load();
    if (work && work->core.get<GameplayCoreSceneSetupData>() == self) {
        if (auto task = work->task.get<ManagedTask>()) { work->taskReused = true; return task; }
        auto task = AudioPreflight_CoreTask(self);
        work->task.set(task);
        return task;
    }
    return AudioPreflight_CoreTask(self);
}

MAKE_AUTO_HOOK_MATCH(AudioPreflight_AcquireAudio,
    static_cast<System::Threading::Tasks::Task_1<UnityW<UnityEngine::AudioClip>>* (GlobalNamespace::AudioClipAsyncLoader::*)(GlobalNamespace::IFilePathSongAudioClipProvider*)>(&GlobalNamespace::AudioClipAsyncLoader::Load),
    System::Threading::Tasks::Task_1<UnityW<UnityEngine::AudioClip>>*, GlobalNamespace::AudioClipAsyncLoader* self, GlobalNamespace::IFilePathSongAudioClipProvider* provider) {
    auto result = AudioPreflight_AcquireAudio(self, provider);
    auto work = pending.load();
    auto core = work ? work->core.get<GameplayCoreSceneSetupData>() : nullptr;
    if (work && !work->handedToGame && core && core->_audioClipAsyncLoader == self && core->beatmapLevelData &&
        reinterpret_cast<Il2CppObject*>(provider) == reinterpret_cast<Il2CppObject*>(core->beatmapLevelData) && result) {
        std::lock_guard lock(work->audioMutex);
        const auto path = provider->get_songAudioClipPath();
        work->audioAcquired = true;
        work->audioLoader.set(self);
        work->audioTask.set(result);
        work->audioPath.set(static_cast<Il2CppString*>(path));
        work->audioCacheKey = self->GetCacheKey(path);
    }
    return result;
}

MAKE_AUTO_HOOK_MATCH(AudioPreflight_PushScenes, &GlobalNamespace::GameScenesManager::PushScenes, void,
    GlobalNamespace::GameScenesManager* self, GlobalNamespace::ScenesTransitionSetupDataSO* setup, float minDuration,
    System::Action* afterDuration, System::Action_1<Zenject::DiContainer*>* finished) {
    auto standard = il2cpp_utils::try_cast<GlobalNamespace::StandardLevelScenesTransitionSetupDataSO>(setup).value_or(nullptr);
    auto core = standard ? standard->gameplayCoreSceneSetupData : nullptr;
    if (!std::string(UnityEngine::Application::get_version()).starts_with("1.40.8") || !core || !core->beatmapLevel ||
        !core->beatmapLevel->levelID.starts_with(u"custom_level_") || self->get_isInTransition() ||
        std::string(UnityEngine::SceneManagement::SceneManager::GetActiveScene().get_name()) != "MainMenu") {
        AudioPreflight_PushScenes(self, setup, minDuration, afterDuration, finished); return;
    }
    // The modal owns user interaction while this request is pending. Never
    // launch a second selection or silently replace a cancelled request.
    if (pending.load()) {
        audioGuardLogger.warn("Ignoring another start while song preparation is pending");
        return;
    }
    auto work = std::make_shared<Pending>();
    try {
        auto main = UnityEngine::Object::FindObjectOfType<MainFlowCoordinator*>(true);
        auto flow = main ? main->YoungestChildFlowCoordinatorOrSelf() : UnityW<HMUI::FlowCoordinator>();
        auto dialog = main ? main->_simpleDialogPromptViewController : UnityW<SimpleDialogPromptViewController>();
        if (!flow || !dialog) throw std::runtime_error("Menu error dialog is unavailable; refusing unsafe level start");
        work->manager.set(self); work->setup.set(setup); work->core.set(core);
        work->flow.set(flow.ptr()); work->dialog.set(dialog.ptr());
        work->afterDuration.set(afterDuration); work->finished.set(finished);
        work->resume = [self, setup, minDuration, afterDuration, finished] {
            Hook_AudioPreflight_PushScenes::AudioPreflight_PushScenes(self, setup, minDuration, afterDuration, finished);
        };
        pending.store(work);
        show(work, false);
        work->task.set(core->LoadTransformedBeatmapDataAsync());
        poll(work);
    } catch (const std::exception& error) {
        audioGuardLogger.error("Song start refused before scene activation: {}", error.what());
        work->cancelled = true;
        auto task = work->task.get<ManagedTask>();
        if (!task || task->get_IsCompleted()) finishCancelled(work);
        else {
            showCancelling(work);
            BSML::MainThreadScheduler::ScheduleNextFrame([weak = std::weak_ptr<Pending>(work)] { poll(weak); });
        }
    }
}
