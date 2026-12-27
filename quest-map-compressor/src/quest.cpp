#include "compressor.hpp"
#include "restore.hpp"
#include "restore_library.hpp"
#include "map_files.hpp"
#include "virtual_library.hpp"
#include "quest_virtual.hpp"
#include "jobs.hpp"
#include "serial_executor.hpp"
#include "charging.hpp"
#include "library_lock.hpp"
#include "storage.hpp"
#include "background_schedule.hpp"
#include "quest_opus.hpp"
#include "quest_audio_lifecycle.hpp"
#include "quest_progress.hpp"
#include "../vendor/bsquest-common/update_notice.hpp"
#include "UnityEngine/Application.hpp"
#include "scotland2/shared/modloader.h"
#if QMC_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/hooking.hpp"
#else
#include "beatsaber-hook/shared/utils/hooking.hpp"
#endif
#if QMC_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
namespace il2cpp_functions = i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#endif
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "GlobalNamespace/GameScenesManager.hpp"
#include "GlobalNamespace/MainMenuViewController.hpp"
#include "GlobalNamespace/GameSongController.hpp"
#include "HMUI/ViewController.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "HMUI/TextSegmentedControl.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/TextAnchor.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/UI/Toggle.hpp"
#include "TMPro/TextAlignmentOptions.hpp"
#include <array>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <cctype>
#include <optional>
#include <mutex>
#include <sstream>
#include <thread>
#include <set>
#include <unordered_map>
#include <sys/resource.h>
#include "paper2_scotland2/shared/logger.hpp"

#ifdef QMC_DEVICE_VALIDATION
namespace qmc::quest { void beginDeviceValidation(); }
#endif

extern "C" __attribute__((visibility("default"))) int QMC_LibraryMutationProtocol(){return 1;}

namespace {
using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
const qmc::fs::path modDir = "/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressor";
const qmc::fs::path mapsDir = "/sdcard/ModData/com.beatgames.beatsaber/Mods/SongCore/CustomLevels";
constexpr auto jobLogger = Paper::ConstLoggerContext("QuestMapCompressor_Jobs");
std::atomic_bool cancelJob{false}, busy{false}, restoring{false};
// False while a scheduled check has not found anything to do yet: the menu
// must not jump to the progress page every time it looks.
std::atomic_bool working{false};
qmc::Options options;
bool opusAvailable = false, schedulingAvailable = false, streamingAvailable = false;
// All scheduler/config/UI state below belongs to the Unity main thread.
bool autoSuspended = false, updatingAuto = false;
// Where songs live, and whether maps that appear later get the same treatment.
qmc::virtualmap::Mode storageMode = qmc::virtualmap::Mode::local;
bool autoNew = false;
std::atomic_bool convertingNew{false}, passStopped{false}, newMapsFailed{false};
// Whether something the player can see is running. Checks for new maps and
// cleaning up are not: they give way to whatever is asked for.
bool visiblyBusy() { return busy && working; }
void stopHidden();
// "Free up space" was confirmed and has not finished: it survives restarts.
std::atomic_bool passPending{false};
Clock::time_point nextNewMaps{};
std::atomic_uint failedPasses{0};  // in a row
UnityEngine::UI::Toggle* newToggle = nullptr;
HMUI::TextSegmentedControl* modeSelector = nullptr;
HMUI::CurvedTextMeshPro* modeTitle = nullptr;
HMUI::CurvedTextMeshPro* modeText = nullptr;
HMUI::CurvedTextMeshPro* confirmText = nullptr;
HMUI::CurvedTextMeshPro* planText = nullptr;
HMUI::CurvedTextMeshPro* restoreText = nullptr;
UnityEngine::UI::Button* discardButton = nullptr;
// What is left of the running conversion, filled by the worker.
qmc::ProgressBoard board;
qmc::quest::ProgressPanel progressPanel;
const qmc::fs::path ledgerPath = modDir / "streaming-state.json";
const qmc::fs::path cleanedPath = modDir / "cleaned-leftovers.json";
bool compressDuringGameplay = true, pendingStateInvalid = false, resumeSuspended = false;
bool maintenancePending = false;
bool compressWhileCharging=true; // only acts when plugged in, with the helper app
qmc::BackgroundSchedule scenePolicy;
qmc::ForegroundScene foregroundScene = qmc::ForegroundScene::unknown;
qmc::JobStore jobStore(modDir / "pending-compression.json");
std::optional<qmc::PendingJob> pending;
std::atomic_bool refreshPending{false}, retryPending{false};
std::atomic_bool maintenanceContended{false};
Clock::time_point nextResume{}, nextMaintenance{};
unsigned schedulerGeneration = 0;
#if QMC_GAME_GENERATION >= 4503
using TransitionSetup = GlobalNamespace::ScenesTransitionSetupData;
using TransitionSceneNames = System::Collections::Generic::IReadOnlyList_1<StringW>;
using TransitionIterator = GlobalNamespace::GameScenesManager__ScenesTransitionCoroutine_d__58;
#else
using TransitionSetup = GlobalNamespace::ScenesTransitionSetupDataSO;
using TransitionSceneNames = System::Collections::Generic::List_1<StringW>;
using TransitionIterator = GlobalNamespace::GameScenesManager__ScenesTransitionCoroutine_d__52;
#endif
using ManagedHandle = decltype(il2cpp_functions::gchandle_new(static_cast<Il2CppObject*>(nullptr), false));
ManagedHandle sceneManagerHandle{};
std::unordered_map<void*, std::uint64_t> transitionTokens;
std::optional<std::uint64_t> finishedTransition;
void schedule();
HMUI::CurvedTextMeshPro* statusText = nullptr;
HMUI::ViewController* activeView = nullptr;
UnityEngine::GameObject* settingsBody = nullptr;
UnityEngine::GameObject* restoreBody = nullptr;
UnityEngine::GameObject* confirmBody = nullptr;
UnityEngine::GameObject* optionsBody = nullptr;
UnityEngine::GameObject* progressBody = nullptr;
std::mutex statusMutex;
bool convertedUnreadable = false;  // Main thread only.
std::string status = "Choose a mode and press Free up space.";
struct JobThread {
    std::thread value;
    ~JobThread() { cancelJob = true; if (value.joinable()) value.join(); }
} worker;

using Action=std::function<void()>;
std::mutex controlMailboxMutex;
std::vector<Action> controlMailbox;
unsigned controlOutstanding=0; // Main thread only.
void queueControl(std::function<Action()> work,std::function<void(std::string)> failure) {
    ++controlOutstanding;
    try {
        static auto* executor=new qmc::SerialExecutor();
        executor->post([work=std::move(work),failure] {
            Action finish;
            try {finish=work();}
            catch(const std::exception& error){finish=[failure,message=std::string(error.what())]{failure(message);};}
            catch(...){finish=[failure]{failure("Unexpected error while saving state");};}
            std::lock_guard lock(controlMailboxMutex);
            controlMailbox.push_back([finish=std::move(finish)]{--controlOutstanding;if(finish)finish();});
        });
    }catch(const std::exception& error){--controlOutstanding;failure(error.what());}
}
void drainControl() {
    std::vector<Action> completed;
    {std::lock_guard lock(controlMailboxMutex);completed.swap(controlMailbox);}
    for(auto& finish:completed)finish();
}

GlobalNamespace::GameScenesManager* observedSceneManager() {
    return sceneManagerHandle ? reinterpret_cast<GlobalNamespace::GameScenesManager*>(il2cpp_functions::gchandle_get_target(sceneManagerHandle)) : nullptr;
}
void clearSceneObserver() {
    finishedTransition.reset();
    transitionTokens.clear();
    if (sceneManagerHandle) il2cpp_functions::gchandle_free(sceneManagerHandle);
    sceneManagerHandle = {};
}
void observeSceneManager(GlobalNamespace::GameScenesManager* manager) {
    if (manager == observedSceneManager()) return;
    clearSceneObserver();
    sceneManagerHandle = il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(manager), false);
    jobLogger.info("Scene completion observer attached");
}
std::vector<std::string> foregroundScenes(GlobalNamespace::GameScenesManager* manager) {
    // The top stack entry is the logical foreground group. Merely checking
    // loaded scenes would mistake cached/deactivated menus for the foreground.
    auto* stack = manager->__cordl_internal_get__scenesStack();
    if (!stack || stack->get_Count() == 0) return {};
    auto* current = stack->get_Item(stack->get_Count() - 1);
    if (!current) return {};
#if QMC_GAME_GENERATION >= 4503
    auto* names = current->__cordl_internal_get_sceneNames();
#else
    auto* names = current->get_sceneNames();
#endif
    std::vector<std::string> result;
    if (!names || names->get_Count() > 64) return result;
    for (int i = 0; i < names->get_Count(); ++i) {
        auto name = names->get_Item(i);
        if (name) result.push_back(static_cast<std::string>(name));
    }
    return result;
}
bool reconcileScenes(Clock::time_point now) {
    auto* manager = observedSceneManager();
    if (!manager || manager->get_isInTransition()) return false;
    const auto names = foregroundScenes(manager);
    const auto scene = qmc::classifyForegroundScenes(names);
    const auto previous = foregroundScene;
    if (finishedTransition) {
        scenePolicy.finishTransition(*finishedTransition, scene, now);
        finishedTransition.reset();
    }
    scenePolicy.observeScene(scene, now);
    if (!scenePolicy.waitingForTransition()) foregroundScene = scene;
    if (previous != foregroundScene) {
        std::string group;
        for (const auto& name : names) { if (!group.empty()) group += ","; group += name; }
        jobLogger.info("Foreground scenes settled: {}; menu={}", group, foregroundScene == qmc::ForegroundScene::menu);
        if (foregroundScene == qmc::ForegroundScene::menu) {
            nextNewMaps = std::max(nextNewMaps, now + std::chrono::seconds(15));
            jobLogger.info("Menu group entered; worker resumes after 10 seconds without needing the main menu view");
        }
    }
    return !scenePolicy.waitingForTransition();
}

std::string gib(std::uintmax_t bytes) {
    std::ostringstream out; out.setf(std::ios::fixed); out.precision(2);
    out << double(bytes) / (1024 * 1024 * 1024) << " GiB"; return out.str();
}
std::string storageChange(std::int64_t bytes, bool estimate) {
    return std::string(estimate ? "Estimated: " : "Result: ") +
           (bytes >= 0 ? gib(static_cast<std::uintmax_t>(bytes)) + " freed" : gib(static_cast<std::uintmax_t>(-bytes)) + " more used");
}
void setStatus(std::string value) { std::lock_guard lock(statusMutex); status = std::move(value); }
void saveJson(const qmc::fs::path& path, const Json& data) {
    qmc::fs::create_directories(path.parent_path());
    if (!qmc::storage::writeJson(path, data)) {
        static std::atomic_bool reported{false};
        if (!reported.exchange(true)) jobLogger.info("Directory sync is unsupported; state uses file sync and atomic replacement");
    }
}
Json configJson() {
    return {{"bitrate_kbps",options.bitrateKbps},{"codec",options.codec},{"compress_during_gameplay",compressDuringGameplay},
            {"compress_while_charging",compressWhileCharging},{"auto_new",autoNew},
            {"mode",storageMode==qmc::virtualmap::Mode::streaming?"streaming":"local"}};
}
void saveConfig() {
    options.minifyJson=false;
    queueControl([config=configJson()]() -> Action {
        saveJson(modDir/"config.json",config);
        return []{refreshPending=true;};
    },[](std::string error){jobLogger.error("Cannot save config: {}",error);setStatus("Could not save settings: "+error);refreshPending=true;});
}
std::vector<qmc::fs::path> libraryRoots() {
    std::vector<qmc::fs::path> candidates{mapsDir};
    try {
        std::ifstream file("/sdcard/ModData/com.beatgames.beatsaber/Configs/SongCore.json");
        if (file) {
            const auto config = Json::parse(file);
            if (config.contains("RootCustomLevelPaths")) {
                candidates.clear();
                for (const auto& value : config.at("RootCustomLevelPaths")) candidates.emplace_back(value.get<std::string>());
            }
        }
    } catch (...) {}
    std::set<qmc::fs::path> seen;
    std::vector<qmc::fs::path> roots;
    for (const auto& path : candidates) {
        std::error_code error;
        auto canonical = qmc::fs::canonical(path, error);
        if (!error && qmc::fs::is_directory(canonical) && seen.insert(canonical).second) roots.push_back(canonical);
    }
    if (roots.empty()) throw std::runtime_error("SongCore song folders were not found");
    return roots;
}
enum class Panel { main, confirm, restore, options, progress };
Panel currentPanel = Panel::main;
void showPanel(Panel panel) {
    currentPanel = panel;
    // The progress page needs the whole height and says everything itself.
    if (statusText) statusText->get_gameObject()->SetActive(panel != Panel::progress);
    if (progressBody) progressBody->SetActive(panel == Panel::progress);
    if (settingsBody) settingsBody->SetActive(panel == Panel::main);
    if (confirmBody) confirmBody->SetActive(panel == Panel::confirm);
    if (restoreBody) restoreBody->SetActive(panel == Panel::restore);
    if (optionsBody) optionsBody->SetActive(panel == Panel::options);
}
// Keeps the rest of a confirmed pass from running: what is left stays as it is.
void dropPass() {
    passPending = false;
    queueControl([]() -> Action {
        qmc::virtualmap::Ledger ledger(ledgerPath);
        if (ledger.fullPass()) {
            std::atomic_bool running{false};
            ledger.baseline(libraryRoots(), running);
            ledger.endFullPass();
            ledger.save();
        }
        return [] {};
    }, [](std::string error) { jobLogger.error("Cannot drop the pending pass: {}", error); });
}
void showMode() {
    const bool streaming = storageMode == qmc::virtualmap::Mode::streaming;
    if (modeSelector) modeSelector->SelectCellWithNumber(streaming ? 1 : 0);
    if (modeTitle) modeTitle->set_text(streaming ? "<color=#FFB347><b>STREAMING</b></color>"
                                                 : "<color=#5BC8FF><b>LOCAL COMPRESSION</b></color>");
    if (modeText) modeText->set_text(streaming
        ? "Songs are downloaded from BeatSaver when you play them.\nNotes and lights use Zstandard; covers become JPG.\nNeeds Internet. Frees the most space."
        : "Songs stay on the headset, re-encoded to Opus.\nNotes and lights use Zstandard; covers become JPG.\nKeeps working without Internet.");
    if (confirmText) confirmText->set_text(streaming
        ? "<color=#FFB347><b>SWITCH TO STREAMING?</b></color>\n\nCompresses map data and covers, and deletes the audio of maps\nthat BeatSaver offers in the exact same version.\nEach song downloads when you play it: no Internet, no music.\nIf a map is removed from BeatSaver, its audio is gone.\n\nIf the game closes, it continues when you return to the menu.\nPress Restore originals before uninstalling this mod."
        : "<color=#5BC8FF><b>COMPRESS ON THE HEADSET?</b></color>\n\nCompresses map data, covers and songs. It can take hours.\nSongs compressed at another bitrate get their original downloaded\nagain; if BeatSaver no longer has it, they stay as they are.\nRe-encoded covers cannot be restored.\n\nIf the game closes, it continues when you return to the menu.\nPress Restore originals before uninstalling this mod.");
}
void stopHidden() {
    if (!busy || working) return;
    // It looks at the stop flag between files, so this is short.
    cancelJob = true;
    if (worker.value.joinable()) worker.value.join();
}
void selectMode(qmc::virtualmap::Mode mode) {
    if (mode == storageMode) return;
    if (visiblyBusy()) {
        setStatus("Stop the current task before changing the mode.");
        showMode(); // puts the selector back
        return;
    }
    stopHidden();
    if (passPending) dropPass();
    storageMode = mode;
    showMode();
    saveConfig();
    setStatus("Mode changed. Press Free up space to apply it to your maps.");
}
std::string pauseReason() {
    if (!busy || !working) return {};
    if (qmc::backgroundPaused())
        return qmc::backgroundPowerPaused() ? "Paused: check charger, temperature or the wake helper." :
               scenePolicy.waitingForTransition() ? "Paused: changing scene." :
               foregroundScene == qmc::ForegroundScene::menu ? "Resuming in the menu shortly." : "Paused outside the menu.";
    if (qmc::activeAudioLoads()) return "Paused: loading audio.";
    return {};
}
void updateStatus() {
    if (!activeView || !statusText || !activeView->get_gameObject()->get_activeInHierarchy()) return;
    std::string value;
    { std::lock_guard lock(statusMutex); value = status; }
    // Anything running takes over the main page; settings stay reachable.
    const bool visible = busy && working;
    if (visible && (currentPanel == Panel::main || currentPanel == Panel::confirm)) showPanel(Panel::progress);
    else if (!visible && currentPanel == Panel::progress) showPanel(Panel::main);
    if (currentPanel == Panel::progress) {
        auto notice = pauseReason();
        if (notice.empty() && cancelJob) notice = "Stopping...";
        progressPanel.show(value, notice, board.snapshot(300));
        return;
    }
    if (discardButton) discardButton->get_gameObject()->SetActive(!busy && (pending || passPending || pendingStateInvalid));
    if (!busy && pending && Clock::now() < nextResume && !resumeSuspended)
        value = "Pending: waiting to retry.\n" + value;
    static std::atomic_uint64_t freeBytes{UINT64_MAX};
    static std::atomic_bool checkingSpace{false};
    static Clock::time_point nextSpaceCheck{};
    if(Clock::now()>=nextSpaceCheck&&!checkingSpace.exchange(true)) {
        nextSpaceCheck=Clock::now()+std::chrono::seconds(10);
        try {
            static auto* queries=new qmc::SerialExecutor();
            queries->post([] {
                try{freeBytes=qmc::fs::space(mapsDir).available;}catch(...){freeBytes=UINT64_MAX;}
                checkingSpace=false;
            });
        }catch(...){checkingSpace=false;}
    }
    const auto available=freeBytes.load();
    value=(available==UINT64_MAX?std::string("Checking free space...\n"):"Free: "+gib(available)+"\n")+value;
    if (convertedUnreadable)
        value = "<color=#FF7070>Your converted maps cannot load or play right now.\nReinstall SongCore Fast, or press Restore originals.</color>\n" + value;
    statusText->set_text(value);
}
void loadPending() {
    queueControl([]() -> Action {
        auto saved=jobStore.load();
        const bool cleanup=!jobStore.cleanupRoots().empty()||!qmc::fs::exists(cleanedPath);
        return [saved=std::move(saved),cleanup] {
            pending=saved;pendingStateInvalid=false;maintenancePending=cleanup;
            if(pending&&pending->retryAfter) {
                const auto wall=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                nextResume=Clock::now()+std::chrono::seconds(std::clamp<std::int64_t>(pending->retryAfter-wall,0,1800));
            }
        };
    },[](std::string error){pendingStateInvalid=true;autoSuspended=true;jobLogger.error("Cannot load pending job: {}",error);setStatus("Invalid pending state; press Discard pending.\n"+error);});
}
std::string briefError(std::string message) {
    // Keep the panel readable; the full path and diagnostic remain in the report.
    if (const auto path = message.find(" [\""); path != std::string::npos) message.resize(path);
    if (message.starts_with("filesystem error: ")) message.erase(0, 18);
    if (message.size() > 150) message = message.substr(0, 147) + "...";
    return message;
}
std::string conversionSummary(const Json& report) {
    const auto saved = report.at("saved_bytes").get<std::int64_t>();
    const auto count = [&](const char* key) { return std::to_string(report.value(key, 0u)); };
    std::string text = report.value("offline", false) ? "No Internet; it will be retried." :
                       report.value("low_disk", false) ? "Not enough free space for some maps; it will be retried." :
                       report.value("retry_pending", false) ? "Incomplete; it will be retried." : "Done.";
    text += saved >= 0 ? " Freed: " + gib(static_cast<std::uintmax_t>(saved))
                       : " Used again: " + gib(static_cast<std::uintmax_t>(-saved));
    text += "\nMaps: " + count("maps") + "; re-encoded: " + count("converted") + "; to streaming: " + count("songs") +
            "; errors: " + count("errors");
    if (report.value("not_published", 0u)) text += "\nOriginal not on BeatSaver (audio kept): " + count("not_published");
    if (report.value("crash_skipped", 0u))
        text += "\nSkipped, the game closed on them: " + count("crash_skipped") + " (Free up space retries them)";
    if (report.contains("first_error")) text += "\nError: " + briefError(report.at("first_error").get<std::string>());
    return text;
}
// Ends by saying whether the mod can be removed: the reason to restore.
std::string restoreSummary(const Json& report) {
    const auto number = [&](const char* key) { return report.value(key, std::size_t(0)); };
    const auto count = [&](const char* key) { return std::to_string(number(key)); };
    std::string text = report.value("cancelled", false) ? "Restore stopped. What was restored stays." :
                       report.value("offline", false) ? "No Internet; the restore will be retried." :
                       report.value("low_disk", false) ? "Not enough free space; the restore will be retried." :
                       report.value("retry_pending", false) ? "Restore incomplete; it will be retried." : "Restore finished.";
    text += "\nOriginal songs: " + count("restored_audio");
    if (number("transcoded")) text += "; converted to Vorbis (original gone): " + count("transcoded");
    if (number("lost")) text += "; song lost (gone from BeatSaver): " + count("lost");
    if (number("errors")) text += "; errors: " + count("errors");
    text += report.value("safe_to_uninstall", false) ? "\n<color=#7CDB7C>No map needs this mod any more: it is safe to uninstall.</color>"
                                                     : report.value("cancelled", false)              ? "\n<color=#FF7070>Other maps may still need this mod: do not uninstall it yet.</color>"
                                                     : "\n<color=#FF7070>" + count("needs_mod") + " maps still need this mod: do not uninstall it yet.</color>";
    if (report.contains("first_error")) text += "\nFirst problem: " + briefError(report.at("first_error").get<std::string>());
    return text;
}
unsigned planGeneration = 0;                    // Main thread only.
std::shared_ptr<std::atomic_bool> planStop;     // Main thread only.
// Counts, before anything is touched, what the page's Confirm would do.
void preview(HMUI::CurvedTextMeshPro** target, std::function<std::string(const std::vector<qmc::fs::path>&, std::atomic_bool&)> describe) {
    const auto generation = ++planGeneration;
    if (planStop) *planStop = true;
    planStop = std::make_shared<std::atomic_bool>(false);
    if (*target) (*target)->set_text("Checking your maps...");
    try {
        static auto* planner = new qmc::SerialExecutor();
        planner->post([generation, stop = planStop, target, describe = std::move(describe)] {
            qmc::configureBackgroundThread();
            std::string text;
            try { text = describe(qmc::virtualmap::mapFolders(libraryRoots(), *stop), *stop); }
            catch (const std::exception& error) { text = std::string("Cannot check the maps: ") + error.what(); }
            std::lock_guard lock(controlMailboxMutex);
            controlMailbox.push_back([generation, target, text] { if (generation == planGeneration && *target) (*target)->set_text(text); });
        });
    } catch (const std::exception& error) { if (*target) (*target)->set_text(error.what()); }
}
void previewPlan() {
    const qmc::virtualmap::Conversion conversion{storageMode, {}, options};
    preview(&planText, [conversion](const auto& folders, auto& stop) {
        const auto plan = qmc::virtualmap::planConversion(folders, conversion, stop);
        if (plan.items.empty()) return std::string("No songs to convert. Map data and covers are still compressed.");
        auto text = "<b>" + std::to_string(plan.items.size()) + " of " + std::to_string(folders.size()) + " songs</b> to convert";
        if (plan.download) text += "; " + std::to_string(plan.download) + " originals to download (" + gib(plan.downloadBytes) + ")";
        return text + (plan.savedBytes >= 0 ? "\nAbout " + gib(static_cast<std::uintmax_t>(plan.savedBytes)) + " would be freed by the songs"
                                            : "\nAbout " + gib(static_cast<std::uintmax_t>(-plan.savedBytes)) + " more would be used by the songs");
    });
}
void previewRestore() {
    preview(&restoreText, [](const auto& folders, auto& stop) {
        const auto plan = qmc::planRestore(folders, nullptr, stop);
        if (plan.items.empty()) return std::string("<color=#7CDB7C>No map needs this mod: it is already safe to uninstall.</color>");
        const auto needed = static_cast<std::uintmax_t>(std::max<std::int64_t>(plan.neededBytes, 0));
        const auto free = qmc::fs::space(mapsDir).available;
        auto text = "<b>" + std::to_string(plan.items.size()) + " maps</b>; " + std::to_string(plan.songs) + " songs to download (" + gib(plan.downloadBytes) +
                    ")\nNeeds about " + gib(needed) + " more; free: " + gib(free);
        if (needed + (128ULL << 20) > free) text += "\n<color=#FF7070>Not enough: it will restore what fits and wait for space.</color>";
        return text;
    });
}
void stopPreview() {
    ++planGeneration;
    if (planStop) *planStop = true;
}
// A new bitrate or codec reaches the songs when the whole library is run again.
void audioSettingChanged() {
    saveConfig();
    if (busy) setStatus("The running task keeps its audio settings.\nStop it and press Free up space to apply the new ones.");
    else {
        if (passPending) dropPass();
        setStatus("Press Free up space to apply this to your songs.");
    }
}

bool takeWorker(bool manual) {
    if (manual) stopHidden();
    return !busy.exchange(true);
}
bool readyFor(bool manual) {
    if (!schedulingAvailable) { setStatus("Background pausing could not be verified; check the log."); return false; }
    if (controlOutstanding) { if (manual) setStatus("Saving state; try again in a moment."); return false; }
    return true;
}
// `player`: asked for now, instead of continuing a saved request. The caller has
// already checked readyFor().
void start(bool apply,bool restore=false,bool player=true) {
    if(!takeWorker(player)){setStatus("Something is already running. Stop it first.");return;}
    if(worker.value.joinable())worker.value.join();
    auto jobOptions=options;jobOptions.apply=apply;jobOptions.minifyJson=false;
    cancelJob=false;restoring=restore;resumeSuspended=false;working=true;
    setStatus("Preparing...");
    queueControl([apply,restore,player,jobOptions,charging=compressWhileCharging,opus=opusAvailable]() mutable -> Action {
    std::optional<qmc::PendingJob> request;
    std::vector<qmc::fs::path> roots;

        if (apply) {
            const auto saved=jobStore.load();
            if (saved && (!restore || saved->operation == "restore")) request = saved;
            else {
                qmc::PendingJob fresh; fresh.options = jobOptions; fresh.roots = libraryRoots();
                fresh.operation = restore ? "restore" : "compression";
                request = jobStore.save(std::move(fresh));
            }
            jobOptions = request->options; roots = request->roots;
            restore = request->operation == "restore";
        } else roots = libraryRoots();
        if (!restore && jobOptions.codec == "opus" && !opus)
            throw std::runtime_error("Opus loader unavailable; the pending task is kept.");
        // A saved root must still refer to the exact library captured at start.
        for (const auto& root : roots)
            if (!qmc::fs::is_directory(root) || qmc::fs::canonical(root) != root)
                throw std::runtime_error("Library unavailable; it will be retried later.");

        return [jobOptions,restore,roots,request,apply,charging,player] {
            if(cancelJob){busy=false;refreshPending=true;return;}
            pending=request;restoring=restore;
    if (request) jobLogger.info("Starting compression job {}; libraries={}; codec={}; target={}", request->id, roots.size(), jobOptions.codec, jobOptions.bitrateKbps);
    setStatus(restore ? "Preparing to restore..." : apply ? "Compressing; progress survives restarts..." : "Analyzing...");
    try {
        worker.value = std::thread([jobOptions, restore, roots, request,charging,player] {
            qmc::configureBackgroundThread();
            bool retry = false;
            try {
                qmc::android::Awake awake(charging&&jobOptions.apply);
                qmc::backgroundCheckpoint(cancelJob);
                const auto libraryLease=qmc::tryLibraryMutation(qmc::libraryMutationLockPath);
                if(!libraryLease)throw std::runtime_error("Another mod is using the library; the task will be retried.");
                if (restore) {
                    qmc::virtualmap::CrashGuard guard(modDir / "restore-guard.json");
                    if (player) guard.forget();
                    qmc::RestoreOptions how;
                    how.board = &board;
                    how.guard = &guard;
                    const auto report = qmc::restoreLibraries(roots, how, qmc::quest::memoryDownload(true), cancelJob, setStatus);
                    saveJson(modDir / "last-restore-report.json", report);
                    retry = report.value("retry_pending", false);
                    if (request && !cancelJob && !retry) jobStore.complete(request->id);
                    jobLogger.info("Restore finished: {}", restoreSummary(report));
                    setStatus(restoreSummary(report));
                } else {
                    Json report{{"codec", jobOptions.codec}, {"target_kbps", jobOptions.bitrateKbps}, {"apply", jobOptions.apply},
                                {"minify_json", false}, {"maps", 0}, {"saved_bytes", 0LL}, {"estimated_saving_bytes", 0LL},
                                {"files", Json::array()}, {"roots", Json::array()}, {"converted_audio",0u},{"skipped_files",0u},{"errors",0u},{"truncated_rows",0u}};
                    for (size_t i = 0; i < roots.size() && !cancelJob; ++i) {
                        if (!qmc::fs::is_directory(roots[i]) || qmc::fs::canonical(roots[i]) != roots[i])
                            throw std::runtime_error("Library unavailable.");
                        auto part = qmc::run(roots[i], jobOptions, cancelJob, [i, count = roots.size()](const auto& name) {
                            setStatus("Library " + std::to_string(i + 1) + "/" + std::to_string(count) + "\n" + name);
                        });
                        report["roots"].push_back(roots[i].string());
                        report["maps"] = report["maps"].get<size_t>() + part["maps"].get<size_t>();
                        for (const auto key : {"saved_bytes", "estimated_saving_bytes"})
                            report[key] = report[key].get<std::int64_t>() + part[key].get<std::int64_t>();
                        for(const auto* key:{"converted_audio","skipped_files","errors","truncated_rows"})report[key]=report[key].get<std::size_t>()+part.value(key,std::size_t(0));
                        retry=retry||part.value("retry_pending",false);
                        if(!report.contains("first_error")&&part.contains("first_error"))report["first_error"]=part["first_error"];
                        for (auto& row : part["files"]) {
                            if(report["files"].size()<4096)report["files"].push_back(std::move(row));
                            else report["truncated_rows"]=report["truncated_rows"].get<std::size_t>()+1;
                        }
                    }
                    report["cancelled"] = cancelJob.load();
                    const auto errors=report["errors"].get<std::size_t>(),compressed=report["converted_audio"].get<std::size_t>(),skipped=report["skipped_files"].get<std::size_t>();
                    const auto firstError=report.value("first_error",std::string());
                    report["converted_audio"] = compressed; report["skipped_files"] = skipped; report["errors"] = errors;
                    report["retry_pending"] = retry;
                    if (!firstError.empty()) report["first_error"] = firstError;
                    saveJson(modDir / "last-report.json", report);
                    // Permanent per-file errors are reported once. Only an
                    // unfinished/cancelled or transient failure keeps the job.
                    if (request && !cancelJob && !retry) jobStore.complete(request->id);
                    setStatus(std::string(cancelJob ? "Cancelled. " : retry ? "Pending; retrying automatically. " : "Done. ") +
                              storageChange(report[jobOptions.apply ? "saved_bytes" : "estimated_saving_bytes"].get<std::int64_t>(), !jobOptions.apply) +
                              "\nConverted: " + std::to_string(compressed) + "; skipped: " + std::to_string(skipped) + "; errors: " + std::to_string(errors) +
                              (firstError.empty() ? "" : "\nError: " + briefError(firstError)));
                    jobLogger.info("Compression job {} finished; converted={}; errors={}; retry={}; cancelled={}",
                                   request ? request->id : "analysis", compressed, errors, retry, cancelJob.load());
                    if (!firstError.empty()) jobLogger.error("First compression error: {}", firstError);
                }
            } catch (const std::exception& e) {
                retry = !cancelJob && request.has_value();
                jobLogger.error("Library task failed: {}", e.what());
                setStatus(cancelJob ? "Stopped. Pending maps are kept." :
                          std::string(e.what()) + (request ? "\nThe pending task will be retried automatically." : ""));
            } catch (...) {
                retry = !cancelJob && request.has_value();
                jobLogger.error("Unknown library task failure"); setStatus("Unexpected error; the pending task is kept.");
            }
            if(retry && request && !cancelJob)try{jobStore.defer(request->id);}catch(const std::exception& error){jobLogger.error("Cannot persist retry: {}",error.what());}
            retryPending = retry; refreshPending = true;
            restoring = false; busy = false;
        });
    } catch (const std::exception& e) {
        restoring = false; busy = false; nextResume = Clock::now() + std::chrono::minutes(5); setStatus(e.what());
    }
        };
    },[apply](std::string error){busy=false;restoring=false;nextResume=Clock::now()+std::chrono::minutes(5);if(apply)refreshPending=true;setStatus(error);});
}
void cancel() {
    // Stop work immediately; acknowledge durable cancellation only after the
    // single authoritative tombstone commits on the serial control thread.
    autoSuspended=true;resumeSuspended=true;
    // New maps are still converted after this; the pass that was running is not
    // resumed. Set first: the worker looks at it as soon as it sees the stop.
    passStopped=true;cancelJob=true;
    if(!busy&&passPending)dropPass();
    setStatus("Stopping...");
    queueControl([config=configJson()]() -> Action {
        jobStore.cancelAndDisableAuto(modDir/"config.json",config);
        return []{pending.reset();pendingStateInvalid=false;refreshPending=true;setStatus("Stopped. What was done stays, and it will not resume by itself.\nPress Free up space or Restore originals to continue either way.");};
    },[](std::string error){refreshPending=true;setStatus("Stopped; it may resume after a restart.\nCould not save the cancellation: "+error);});
}
void setAutoNew(bool value) {
    autoNew = value;
    updatingAuto = true; if (newToggle) newToggle->set_isOn(value); updatingAuto = false;
    saveConfig();
}
// Stopping a pass means "leave the rest": only maps added later are converted.
void forgetStoppedPass(const std::vector<qmc::fs::path>& roots) {
    if (!passStopped.exchange(false)) return;
    std::atomic_bool running{false};
    qmc::virtualmap::Ledger ledger(ledgerPath);
    ledger.baseline(roots, running);
    ledger.endFullPass();
    ledger.save();
    passPending = false;
}
void restoreConfirmed() {
    // Checked before queueing anything below, which would make it fail.
    if (!readyFor(true)) return;
    if (visiblyBusy()) { setStatus("Stop the current task before restoring."); return; }
    // Saving the restore operation disables automatic compression in the same
    // authoritative commit. Do not create a cancellation/start crash window.
    resumeSuspended = false; autoSuspended = true;
    stopPreview();
    stopHidden();  // it could save the pass that is dropped below
    // Converting, now or later, would delete the originals again.
    if (autoNew) setAutoNew(false);
    dropPass();
    showPanel(Panel::main); start(true, true);
}
// Applies the chosen mode. `manual` asks for the whole library; otherwise it
// runs from the menu scheduler and continues that request, or takes new maps.
// Every map is converted on its own, so it is safe to stop and repeat.
void startConversion(bool manual) {
    if (manual) {
        if (!readyFor(true)) return;
        if (!streamingAvailable) {
            setStatus("Missing support: update SongCore Fast, which must read compressed maps."); return;
        }
    }
    if (!takeWorker(manual)) {
        if (manual) setStatus("Something is already running. Stop it first.");
        return;
    }
    if (worker.value.joinable()) worker.value.join();
    cancelJob = false; restoring = false; passStopped = false; convertingNew = !manual; working = manual;
    qmc::virtualmap::Conversion conversion{storageMode, qmc::quest::coverEncoder(), options};
    conversion.audio.apply = true;
    conversion.board = &board;
    // Encoding leaves one core for the game, and stands still but for one
    // thread while a level is played.
    conversion.workers = 3;
    stopPreview();
    if (manual) {
        failedPasses = 0;
        // A restore that was waiting to be retried would undo this.
        resumeSuspended = false;
        pending.reset();
        queueControl([]() -> Action { jobStore.cancel(); return [] {}; },
                     [](std::string error) { jobLogger.error("Cannot drop the pending task: {}", error); });
        // Freeing space also covers maps added from now on.
        setAutoNew(true);
        passPending = true;
        showPanel(Panel::progress);
        setStatus("Preparing...");
    }
    try {
        worker.value = std::thread([manual, conversion, takeNew = autoNew, charging = compressWhileCharging] {
            qmc::configureBackgroundThread();
            std::vector<qmc::fs::path> roots;
            try {
                qmc::virtualmap::Ledger ledger(ledgerPath);
                // Recorded before anything else: from here on it is resumed
                // even if the game dies or the library is busy now.
                if (manual) { ledger.beginFullPass(); ledger.save(); }
                qmc::backgroundCheckpoint(cancelJob);
                roots = libraryRoots();
                qmc::virtualmap::CrashGuard guard(modDir / "conversion-guard.json");
                if (manual) guard.forget();
                auto guarded = conversion;
                guarded.guard = &guard;
                bool work = ledger.fullPass();
                if (!work && takeNew) {
                    if (ledger.unknown()) {
                        ledger.baseline(roots, cancelJob);
                        ledger.save();
                        jobLogger.info("Only maps added from now on will be converted");
                    }
                    work = !ledger.pending(roots, std::chrono::seconds(60), cancelJob).empty();
                }
                // Busy library: another mod is writing maps.
                std::shared_ptr<void> lease;
                if (work) lease = qmc::tryLibraryMutation(qmc::libraryMutationLockPath);
                if (work && !lease) {
                    jobLogger.info("Conversion waits: another mod is using the library");
                    if (manual) setStatus("Waiting for another mod to finish; it starts on its own.");
                }
                if (lease) {
                    working = true;
                    qmc::android::Awake awake(charging);
                    jobLogger.info("Conversion started; full={}; mode={}", ledger.fullPass(),
                                   conversion.mode == qmc::virtualmap::Mode::streaming ? "streaming" : "local");
                    const auto report = qmc::virtualmap::keepConverted(roots, ledger, guarded, qmc::quest::memoryDownload(true),
                                                                       cancelJob, setStatus);
                    saveJson(modDir / "last-conversion-report.json", report);
                    jobLogger.info("Conversion finished: {}", conversionSummary(report));
                    setStatus(conversionSummary(report));
                    newMapsFailed = report.value("retry_pending", false);
                    if (!newMapsFailed) failedPasses = 0;
                }
                passPending = ledger.fullPass();
            } catch (const std::exception& error) {
                jobLogger.error("Conversion stopped: {}", error.what());
                if (manual || !cancelJob) setStatus(cancelJob ? "Cancelled. What was converted stays; press Free up space to continue."
                                                              : std::string(error.what()));
                newMapsFailed = !cancelJob;
                try { forgetStoppedPass(roots); }
                catch (const std::exception& failure) { jobLogger.error("Cannot remember the stopped pass: {}", failure.what()); }
            }
            convertingNew = false; refreshPending = true; busy = false;
        });
    } catch (const std::exception& error) { convertingNew = false; busy = false; setStatus(error.what()); }
}
void startCleanup() {
    if(busy.exchange(true))return;
    if(worker.value.joinable())worker.value.join();
    cancelJob=false;maintenancePending=false;working=false;
    try { worker.value=std::thread([] {
        qmc::configureBackgroundThread();
        try {
            const auto libraryLease=qmc::tryLibraryMutation(qmc::libraryMutationLockPath);
            if(!libraryLease){maintenanceContended=true;busy=false;return;}
            // Versions before 0.9 could not recognise their own unfinished
            // files after the headset restarted: look everywhere once.
            auto folders=jobStore.cleanupRoots();
            if(!qmc::fs::exists(cleanedPath))for(auto& root:libraryRoots())folders.push_back(std::move(root));
            const auto errors=qmc::cleanupLibraryArtifacts(folders,cancelJob);
            if(cancelJob)refreshPending=true;
            else if(errors.empty()){jobStore.cleanupComplete();saveJson(cleanedPath,Json{{"version",QMC_MOD_VERSION}});}
            else saveJson(modDir/"last-cleanup-report.json",errors);
        }catch(const std::exception& error){jobLogger.error("Cleanup pending: {}",error.what());if(cancelJob)refreshPending=true;}
        // Do not busy-loop on an ownership conflict. Startup or the next user
        // operation retries; the durable cleanup roots remain in the ledger.
        busy=false;
    }); }catch(...){busy=false;maintenancePending=true;}
}
void tick(unsigned generation);
void armTick(unsigned generation) {
    try {
        BSML::MainThreadScheduler::ScheduleNextFrame([generation] {
            if (generation != schedulerGeneration) return;
            const auto deadline = Clock::now() + std::chrono::seconds(1);
            try {
                // BSML ScheduleAfterTime uses Unity deltaTime, which can be
                // zero in paused/results screens. This deadline is unscaled.
                BSML::MainThreadScheduler::ScheduleUntil(
                    [generation, deadline] { return generation != schedulerGeneration || Clock::now() >= deadline; },
                    [generation] { if (generation == schedulerGeneration) tick(generation); });
            } catch (...) { qmc::setBackgroundPaused(true); jobLogger.error("Cannot enqueue unscaled background tick"); }
        });
    } catch (...) { qmc::setBackgroundPaused(true); jobLogger.error("Cannot rearm background scheduler"); }
}
void tick(unsigned generation) {
    if (generation != schedulerGeneration) return;
    try {
    drainControl();
    const auto now = Clock::now();
    if(maintenanceContended.exchange(false)){maintenancePending=true;nextMaintenance=now+std::chrono::seconds(30);}
    const bool sceneReady = reconcileScenes(now);
    const auto mode = sceneReady ? scenePolicy.mode(now, compressDuringGameplay, restoring) : qmc::BackgroundMode::paused;
    qmc::setBackgroundGameplay(mode == qmc::BackgroundMode::gameplay);
    qmc::setBackgroundPaused(!schedulingAvailable || mode == qmc::BackgroundMode::paused);
    static auto previousMode = qmc::BackgroundMode::paused;
    if (mode != previousMode) {
        jobLogger.info("Worker policy: {}", mode == qmc::BackgroundMode::menu ? "running in menu" :
                       mode == qmc::BackgroundMode::gameplay ? "paced gameplay" : "paused");
        previousMode = mode;
    }
    board.tick(now, qmc::backgroundPaused() || qmc::activeAudioLoads());
    const bool menuReady = sceneReady && scenePolicy.menuReady(now);
    // Disk bookkeeping can wait for an idle menu. Do not open/parse state
    // files on Unity's main thread while a song is running or loading.
    if (menuReady && !controlOutstanding && refreshPending.exchange(false)) {
        loadPending();
        retryPending.exchange(false); // loadPending restored the durable deadline.
    }
    // Failed downloads and busy servers are not worth retrying every few seconds.
    if (newMapsFailed.exchange(false)) {
        nextNewMaps = now + std::chrono::minutes(std::min(10u << std::min(failedPasses.load(), 4u), 120u));
        ++failedPasses;
    }
    if (!busy && !controlOutstanding && !pendingStateInvalid && schedulingAvailable && menuReady) {
        // A cleanup that has to wait must not hold back everything else.
        if (maintenancePending && now >= nextMaintenance) startCleanup();
        else if (pending && !resumeSuspended && now >= nextResume) {
            nextResume = now + std::chrono::minutes(5);
            start(true, false, false); // A saved request resumes on its own.
        } else if ((autoNew || passPending) && streamingAvailable && now >= nextNewMaps) {
            nextNewMaps = now + std::chrono::seconds(30); startConversion(false);
        }
    }
    updateStatus();
    } catch (const std::exception& error) {
        qmc::setBackgroundPaused(true);
        jobLogger.error("Background scheduler tick failed; retrying: {}", error.what());
    } catch (...) {
        qmc::setBackgroundPaused(true);
        jobLogger.error("Background scheduler tick failed; retrying");
    }
    // A transient UI/scene query failure must not permanently break the chain.
    if (generation == schedulerGeneration) armTick(generation);
}
void schedule() {
    const auto generation = ++schedulerGeneration;
    armTick(generation);
}
MAKE_HOOK_MATCH(QmcMainMenu, &GlobalNamespace::MainMenuViewController::DidActivate, void,
                GlobalNamespace::MainMenuViewController* self, bool first, bool added, bool enabling) {
    QmcMainMenu(self, first, added, enabling);
    // View activation only rearms scheduling. It must neither be required for
    // returning from gameplay nor restart the menu's existing grace period.
    jobLogger.info("Main menu view activated");
    schedule();
}
MAKE_HOOK_MATCH(QmcSceneTransition, &GlobalNamespace::GameScenesManager::ScenesTransitionCoroutine,
                System::Collections::IEnumerator*, GlobalNamespace::GameScenesManager* self,
                TransitionSetup* setup,
                TransitionSceneNames* present,
                GlobalNamespace::GameScenesManager_ScenePresentType presentType,
                TransitionSceneNames* dismiss,
                GlobalNamespace::GameScenesManager_SceneDismissType dismissType,
                float minDuration, bool garbageCollector, System::Action* afterMinimum,
                System::Action_1<Zenject::DiContainer*>* extraBindings,
                System::Action_1<Zenject::DiContainer*>* finished) {
    const auto token = scenePolicy.beginTransition(); finishedTransition.reset(); foregroundScene = qmc::ForegroundScene::unknown;
    qmc::setBackgroundGameplay(false);
    qmc::setBackgroundPaused(true);
    try { observeSceneManager(self); }
    catch (const std::exception& error) { jobLogger.error("Cannot observe scene completion: {}", error.what()); }
    catch (...) { jobLogger.error("Cannot observe scene completion"); }
    jobLogger.info("Scene transition; background work paused");
    schedule();
    auto* iterator = QmcSceneTransition(self, setup, present, presentType, dismiss, dismissType, minDuration,
                                        garbageCollector, afterMinimum, extraBindings, finished);
    if (transitionTokens.size() > 128) transitionTokens.clear();
    if (iterator) transitionTokens[iterator] = token;
    return iterator;
}
MAKE_HOOK_MATCH(QmcTransitionStep, &TransitionIterator::MoveNext, bool, TransitionIterator* self) {
    const bool moving = QmcTransitionStep(self);
    if (!moving) {
        if (const auto found = transitionTokens.find(self); found != transitionTokens.end()) {
            if (found->second == scenePolicy.epoch()) {
                // MoveNext=false is actual coroutine completion, rather than
                // the earlier factory call. Wait for the manager to become
                // idle on an unscaled tick before inspecting its foreground.
                finishedTransition = found->second;
                schedule();
            }
            transitionTokens.erase(found);
        }
    }
    return moving;
}
MAKE_HOOK_MATCH(QmcSongStarted, &GlobalNamespace::GameSongController::StartSong, void,
                GlobalNamespace::GameSongController* self, float songTimeOffset) {
    QmcSongStarted(self, songTimeOffset);
    scenePolicy.songStarted();
    // The transition's completion event remains authoritative even when
    // playback starts before the fade/loading coroutine has completely ended.
    bool sceneReady = false;
    try { sceneReady = reconcileScenes(Clock::now()); }
    catch (...) { jobLogger.error("Cannot reconcile song-start scene; scheduler will retry"); }
    const bool enabled = schedulingAvailable && sceneReady && scenePolicy.mode(Clock::now(), compressDuringGameplay, restoring) == qmc::BackgroundMode::gameplay;
    qmc::setBackgroundGameplay(enabled); qmc::setBackgroundPaused(!enabled);
    jobLogger.info("Song started; compression during gameplay={}", enabled);
    schedule();
}
void activate(HMUI::ViewController* view, bool first, bool, bool) {
    activeView = view;
    if (first) {
        auto size = [](auto* component, float height, float width = 100.f) {
            auto go = component->get_gameObject();
            auto* element = go->template GetComponent<UnityEngine::UI::LayoutElement*>();
            if (!element) element = go->template AddComponent<UnityEngine::UI::LayoutElement*>();
            element->set_minHeight(height); element->set_preferredHeight(height); element->set_flexibleHeight(0);
            element->set_minWidth(width); element->set_preferredWidth(width); element->set_flexibleWidth(0);
        };
        auto configure = [](auto* group) {
            group->get_gameObject()->template GetComponent<UnityEngine::UI::ContentSizeFitter*>()->set_enabled(false);
            group->set_childAlignment(UnityEngine::TextAnchor::UpperCenter); group->set_spacing(0.5f);
            group->set_childControlWidth(true); group->set_childForceExpandWidth(true);
            group->set_childControlHeight(true); group->set_childForceExpandHeight(false);
        };
        auto* column = BSML::Lite::CreateVerticalLayoutGroup(view->get_transform()); configure(column);
        auto rect = column->get_rectTransform();
        rect->set_anchorMin({0.5f, 0.5f}); rect->set_anchorMax({0.5f, 0.5f});
        rect->set_pivot({0.5f, 0.5f}); rect->set_anchoredPosition({0, 0}); rect->set_sizeDelta({100, 80});
        statusText = BSML::Lite::CreateText(column->get_transform(), "", TMPro::FontStyles::Normal, 2.5f);
        statusText->set_alignment(TMPro::TextAlignmentOptions::Center); size(statusText, 17);
        const auto panel = [&](UnityEngine::GameObject*& slot) {
            auto* body = BSML::Lite::CreateVerticalLayoutGroup(column->get_transform()); configure(body); size(body, 61);
            slot = body->get_gameObject();
            return body->get_transform();
        };
        const auto row = [&](auto parent, float height) {
            auto* group = BSML::Lite::CreateHorizontalLayoutGroup(parent); configure(group);
            group->set_childForceExpandWidth(false); group->set_spacing(3); size(group, height);
            return group->get_transform();
        };
        const auto button = [&](auto parent, const char* text, float width, std::function<void()> action) {
            auto* created = BSML::Lite::CreateUIButton(parent, text, std::move(action));
            size(created, 8, width);
            return created;
        };
        const auto explanation = [&](auto parent, const char* text, float height) {
            auto* created = BSML::Lite::CreateText(parent, text, TMPro::FontStyles::Normal, 2.7f);
            created->set_alignment(TMPro::TextAlignmentOptions::Center); size(created, height);
            return created;
        };
        const auto backTo = [] { showPanel(Panel::main); };

        const auto main = panel(settingsBody);
        std::array<std::string_view, 2> modeNames{"Local compression", "Streaming"};
        modeSelector = BSML::Lite::CreateTextSegmentedControl(main, UnityEngine::Vector2{0, 0}, UnityEngine::Vector2{80, 7}, std::span<std::string_view>(modeNames), [](int index) {
            selectMode(index == 1 ? qmc::virtualmap::Mode::streaming : qmc::virtualmap::Mode::local);
        });
        size(modeSelector, 7, 80);
        modeTitle = explanation(main, "", 7);
        modeTitle->set_fontSize(4.5f);
        modeText = explanation(main, "", 11);
        explanation(main, "", 2); // keeps the switch apart from the description
        auto* newMaps = BSML::Lite::CreateToggle(main, "Apply to new maps", autoNew, [](bool value) {
            if (updatingAuto || value == autoNew) return;
            // The switch alone leaves the present maps as they are.
            if (value && !busy && !passPending) { std::error_code ignored; qmc::fs::remove(ledgerPath, ignored); }
            setAutoNew(value);
        });
        newToggle = newMaps->toggle; size(newMaps, 7, 78);
        explanation(main, "", 2);
        const auto actions = row(main, 8);
        button(actions, "Free up space", 45, [] {
            if (visiblyBusy()) { setStatus("Stop the current task first."); return; }
            showPanel(Panel::confirm);
            previewPlan();
        });
        // Only there while something is waiting to run again.
        discardButton = button(actions, "Discard pending", 30, cancel);
        discardButton->get_gameObject()->SetActive(false);
        const auto more = row(main, 8);
        button(more, "Restore originals...", 45, [] {
            if (visiblyBusy()) { setStatus("Stop the current task before restoring."); return; }
            showPanel(Panel::restore);
            previewRestore();
        });
        button(more, "Settings...", 30, [] { showPanel(Panel::options); });

        const auto confirm = panel(confirmBody);
        confirmText = explanation(confirm, "", 40);
        planText = explanation(confirm, "", 9);
        const auto accept = row(confirm, 9);
        button(accept, "Confirm", 45, [] { startConversion(true); });
        button(accept, "Back", 45, [] { stopPreview(); showPanel(Panel::main); });

        const auto restore = panel(restoreBody);
        explanation(restore, "<color=#FF7070><b>RESTORE ORIGINALS</b></color>\n\nLeaves your maps ready to play without this mod: downloads the\noriginal songs from BeatSaver, expands map data and stops\nconverting new maps. Do it before uninstalling.\nIf BeatSaver no longer has a song, the compressed one becomes Vorbis.\n\nYou can stop it and compress again at any time.\nIf the game closes, it continues when you return to the menu.", 38);
        restoreText = explanation(restore, "", 9);
        const auto sure = row(restore, 9);
        button(sure, "Confirm", 45, restoreConfirmed);
        button(sure, "Back", 45, [] { stopPreview(); showPanel(Panel::main); });

        const auto settings = panel(optionsBody);
        explanation(settings, "<b>SETTINGS</b>", 6)->set_fontSize(4.5f);
        size(BSML::Lite::CreateToggle(settings, "Use Opus", options.codec == "opus", [](bool value) {
            options.codec = value ? "opus" : "vorbis"; audioSettingChanged();
        }), 7);
        size(BSML::Lite::CreateIncrementSetting(settings, "Bitrate (kbps)", 0, 16, options.bitrateKbps, 96, 320, [](float value) {
            options.bitrateKbps = static_cast<int>(value); audioSettingChanged();
        }), 7);
        size(BSML::Lite::CreateToggle(settings, "Compress while playing", compressDuringGameplay, [](bool value) {
            compressDuringGameplay = value; saveConfig();
        }), 7);
        size(BSML::Lite::CreateToggle(settings, "Keep working asleep while charging", compressWhileCharging, [](bool value) {
            compressWhileCharging = value; saveConfig();
        }), 7);
        explanation(settings, "Opus and bitrate only apply to local compression.\nA new value is applied from the originals, never over a compressed copy.", 10);
        const auto tools = row(settings, 9);
        button(tools, "Analyze", 30, [] { showPanel(Panel::main); if (readyFor(true)) start(false); });
        button(tools, "Back", 30, backTo);

        auto* progress = BSML::Lite::CreateVerticalLayoutGroup(column->get_transform()); configure(progress); size(progress, 79);
        progressBody = progress->get_gameObject();
        progressPanel.build(progress->get_transform(), cancel);

        showMode();
        showPanel(Panel::main);
    }
    updateStatus();
}
}
extern "C" __attribute__((visibility("default"))) void setup(CModInfo* info) noexcept {
    *info = CModInfo{"quest-map-compressor", QMC_MOD_VERSION, 0};
}
extern "C" __attribute__((visibility("default"))) void late_load() noexcept {
    qmc::setBackgroundPaused(true);
    try {
        qmc::fs::create_directories(modDir);
#if QMC_GAME_GENERATION >= 4503
        il2cpp_functions::initialize();
#else
        il2cpp_functions::Init();
#endif
        jobLogger.info("Quest Map Compressor {} built for Beat Saber {}", QMC_MOD_VERSION, QMC_GAME_VERSION);
        const std::string built = QMC_GAME_VERSION;
        const auto game = built.substr(0, built.find('_'));
        const std::string running = static_cast<std::string>(UnityEngine::Application::get_version());
        if (running != game && !running.starts_with(game + "_")) {
            jobLogger.error("Unsupported Beat Saber {}; this build needs {}. Nothing is installed.", running, game);
            return;
        }
        try {
            std::ifstream file(modDir / "config.json");
            if (file) {
                const auto config = Json::parse(file);
                options.bitrateKbps = std::clamp(config.value("bitrate_kbps", qmc::defaultBitrateKbps), 96, 320);
                options.codec = config.value("codec", std::string("opus"));
                if (options.codec != "vorbis") options.codec = "opus";
                compressDuringGameplay = config.value("compress_during_gameplay", true);
                compressWhileCharging=config.value("compress_while_charging",true);
                // Settings written by 0.6 still mean what they did.
                const bool streamed = config.value("auto_stream", false);
                storageMode = config.value("mode", std::string(streamed ? "streaming" : "local")) == "streaming"
                    ? qmc::virtualmap::Mode::streaming : qmc::virtualmap::Mode::local;
                autoNew = config.value("auto_new", streamed || config.value("auto_compress", false));
            }
        } catch (const std::exception& e) { jobLogger.error("Cannot load config: {}", e.what()); }
        options.minifyJson = false;
        passPending = qmc::virtualmap::Ledger(ledgerPath).fullPass();
        BSML::Init();
        opusAvailable = qmc::quest::installOpus();
        try { streamingAvailable = qmc::quest::installVirtualMaps() && opusAvailable; }
        catch (const std::exception& e) { jobLogger.error("Streaming support unavailable: {}", e.what()); }
        // Usually the original SongCore replaced SongCore Fast: say so instead of
        // letting converted maps fail without a reason.
        if (!streamingAvailable) queueControl([]() -> Action {
            std::atomic_bool stop{false};
            const bool found = qmc::virtualmap::hasConvertedMaps(libraryRoots(), stop);
            return [found] {
                convertedUnreadable = found;
                if (found) jobLogger.error("Converted maps cannot load: compressed map support is unavailable");
            };
        }, [](std::string error) { jobLogger.error("Cannot look for converted maps: {}", error); });
        try{qmc::android::initialize();}catch(const std::exception& e){jobLogger.error("Charging support unavailable: {}",e.what());}
        INSTALL_HOOK(jobLogger, QmcMainMenu);
        INSTALL_HOOK(jobLogger, QmcSceneTransition);
        INSTALL_HOOK(jobLogger, QmcTransitionStep);
        INSTALL_HOOK(jobLogger, QmcSongStarted);
#if QMC_GAME_GENERATION >= 4503
        schedulingAvailable = hook_QmcMainMenu::QmcMainMenu && hook_QmcSceneTransition::QmcSceneTransition && hook_QmcTransitionStep::QmcTransitionStep && hook_QmcSongStarted::QmcSongStarted;
#else
        schedulingAvailable = Hook_QmcMainMenu::QmcMainMenu && Hook_QmcSceneTransition::QmcSceneTransition && Hook_QmcTransitionStep::QmcTransitionStep && Hook_QmcSongStarted::QmcSongStarted;
#endif
        jobLogger.info("Persistent background scheduling hooks {}", schedulingAvailable ? "installed" : "unavailable");
        loadPending();
        if (pending) setStatus("A task is pending: it resumes in the menu.");
        nextNewMaps = Clock::now() + std::chrono::seconds(15);
        BSML::Events::onGameDidRestart += [] {
            cancelJob = true; scenePolicy.reset(); foregroundScene = qmc::ForegroundScene::unknown;
            clearSceneObserver();
            qmc::setBackgroundGameplay(false); qmc::setBackgroundPaused(true);
            nextResume = Clock::now() + std::chrono::seconds(10);
            activeView = nullptr; statusText = nullptr; settingsBody = nullptr; restoreBody = nullptr; confirmBody = nullptr; optionsBody = nullptr;
            newToggle = nullptr; modeSelector = nullptr; modeTitle = nullptr; modeText = nullptr; confirmText = nullptr;
            planText = nullptr; restoreText = nullptr; discardButton = nullptr; progressBody = nullptr; currentPanel = Panel::main;
            stopPreview(); progressPanel.reset();
            qmc::quest::cancelOpusLoads();
            qmc::quest::ensureAudioLifecycle();
            schedule();
        };
        BSML::Register::RegisterMainMenuViewControllerMethod("Map Compressor", "Map Compressor", "Compress maps or stream them", activate);
        bsqm::registerUpdateNotice("quest-map-compressor", "Quest Map Compressor", QMC_MOD_VERSION, game.c_str());
        schedule();
#ifdef QMC_DEVICE_VALIDATION
        qmc::quest::beginDeviceValidation();
#endif
    } catch (const std::exception& e) { jobLogger.error("Cannot initialize Map Compressor: {}", e.what()); }
    catch (...) { jobLogger.error("Cannot initialize Map Compressor"); }
}
