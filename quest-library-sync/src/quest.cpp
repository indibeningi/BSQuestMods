#include "sync.hpp"
#include "storage.hpp"
#include "android.hpp"
#include "interop.hpp"
#include "runtime_policy.hpp"
#include "task.hpp"
#include "library_lock.hpp"
#include "../vendor/bsquest-common/update_notice.hpp"
#include "scotland2/shared/modloader.h"
#if QLS_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
namespace il2cpp_functions = i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#endif
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "bsml/shared/BSML/FloatingScreen/FloatingScreen.hpp"
#include "bsml/shared/BSML/Components/Settings/IncrementSetting.hpp"
#include "bsml/shared/BSML/Components/Settings/ToggleSetting.hpp"
#include "songcore/shared/SongCore.hpp"
#include "GlobalNamespace/MainMenuViewController.hpp"
#include "UnityEngine/Resources.hpp"
#include "HMUI/ViewController.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "UnityEngine/Application.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/SceneManagement/Scene.hpp"
#include "UnityEngine/SceneManagement/SceneManager.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include "UnityEngine/UI/Button.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/TextAnchor.hpp"
#include "TMPro/TextAlignmentOptions.hpp"
#include "paper2_scotland2/shared/logger.hpp"
#include <dlfcn.h>
#include <unistd.h>
#include <mutex>
#include <thread>
#include <sys/resource.h>
#include <chrono>
#include <utility>
#ifdef QLS_DEVICE_VALIDATION
#include "bsml/shared/BSML/FlowCoordinators/MainMenuHolderFlowCoordinator.hpp"
#include "../tests/menu_driver.hpp"
#endif

namespace {
using namespace qls;
constexpr auto logger = Paper::ConstLoggerContext("QuestLibrarySync");
const fs::path state = "/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestLibrarySync";
// Everything here happens behind the user's back: it never disables Play, never
// reloads songs on its own and waits while a song is being played or the game is
// not in front. New maps show up when the user reloads songs (the notice offers
// it) or restarts the game.
std::atomic_bool busy{false}, cancelled{false}, finished{false}, hold{false}, playlistsChanged{false}, noticeReady{false};
// Read by the worker's telemetry thread: the main thread stops ticking once the
// game leaves the front, so `hold` cannot tell.
std::atomic_bool away{false};
std::atomic_int freshMaps{0}; // installed since the last song reload
std::shared_ptr<Task> currentTask;
std::chrono::steady_clock::time_point nextCheck{}, songsBusyAt{};
std::shared_ptr<void> libraryLease;
std::string outcome;
bool ranThisLaunch = false;
bool tidied = false;  // leftovers looked at in this launch
bool catchUp = false; // the last run left updates for this launch
long long ranAt = 0;  // as in last-run.json, which a full disk may refuse
HMUI::ViewController* activeView = nullptr;
HMUI::CurvedTextMeshPro* label = nullptr;
UnityW<BSML::FloatingScreen> notice;
HMUI::CurvedTextMeshPro* noticeLabel = nullptr;
int noticeCount = 0;
std::mutex statusMutex;
std::string status = "Not synced yet.";
struct WorkerThread { std::thread thread; ~WorkerThread() { cancelled = true; if (thread.joinable()) thread.join(); } } worker;
std::atomic_bool wakeHeld{false};
std::atomic_uint64_t progressSequence{0};
// Progress ticks change several times a second; logging each one filled the
// headset with hundreds of megabytes of Paperlog.
void setStatus(std::string value, bool routine = false) {
    static std::chrono::steady_clock::time_point logged;
    std::lock_guard guard(statusMutex);
    const bool changed = value != status;
    status = std::move(value); ++progressSequence;
    const auto now = std::chrono::steady_clock::now();
    if (changed && (!routine || now - logged >= std::chrono::seconds(30))) { logged = now; logger.info("{}", status); }
}
void saveRuntime() {
    std::string value; { std::lock_guard guard(statusMutex); value = status; }
    auto now = std::chrono::system_clock::now().time_since_epoch();
    storage::writeJson(fs::weakly_canonical(state) / "runtime-status.json", {{"version", QLS_VERSION}, {"pid", ::getpid()}, {"busy", busy.load()},
        {"wake_lock", wakeHeld.load()}, {"progress_sequence", progressSequence.load()}, {"status", value}, {"paused", hold.load() || away.load()},
        {"fresh_maps", freshMaps.load()},
        {"unix_ms", std::chrono::duration_cast<std::chrono::milliseconds>(now).count()}});
}
struct RuntimeTelemetry {
    std::atomic_bool stop{false};
    std::thread thread;
    RuntimeTelemetry() : thread([this] {
        unsigned counter = 0;
        uint64_t saved = UINT64_MAX;
        while (!stop) {
            if (counter % 8 == 0) try { away = android::inBackground(); } catch (...) { away = false; }
            // Nothing is written while waiting, and that includes songs.
            if (counter++ % 20 == 0 && saved != progressSequence) try { saved = progressSequence; wakeHeld = android::protectionActive(); saveRuntime(); } catch (...) {}
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }) {}
    ~RuntimeTelemetry() { stop = true; if (thread.joinable()) thread.join(); }
};
#ifdef QLS_DEVICE_VALIDATION
UnityEngine::UI::Button* cancelButton = nullptr;
bool useFixtures = false;
#endif
struct Config {
    bool automatic = true, playlists = true, maps = true, notify = true;
    int hours = 12; // 0 = once every time the game starts
    std::string mode() const { return playlists && maps ? "both" : playlists ? "playlists" : maps ? "maps" : ""; }
} config;
long long unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
void loadConfig() {
    try {
        if (!fs::exists(state / "config.json")) return;
        const auto data = Json::parse(readText(state / "config.json", 64 * 1024));
        config.automatic = data.value("auto", true);
        config.playlists = data.value("playlists", true);
        config.maps = data.value("maps", true);
        config.notify = data.value("notify", true);
        config.hours = std::clamp(data.value("hours", 12), 0, 168);
    } catch (const std::exception& e) { logger.warn("Settings ignored: {}", e.what()); }
}
void saveConfig() {
    try {
        storage::writeJson(fs::weakly_canonical(state) / "config.json", {{"auto", config.automatic},
            {"playlists", config.playlists}, {"maps", config.maps}, {"notify", config.notify}, {"hours", config.hours}});
    } catch (const std::exception& e) { setStatus(std::string("Could not save settings: ") + e.what()); }
}
long long lastRun() {
    try { return Json::parse(readText(state / "last-run.json", 4096)).at("unix").get<long long>(); }
    catch (const std::exception&) { return 0; }
}
void markRun() {
    ranThisLaunch = true; ranAt = unixNow();
    try { storage::writeJson(fs::weakly_canonical(state) / "last-run.json", {{"unix", ranAt}}); }
    catch (const std::exception& e) { logger.warn("Cannot record sync time: {}", e.what()); }
}
bool due() {
    if (!config.automatic || config.mode().empty()) return false;
    if (config.hours == 0) return !ranThisLaunch;
    if (catchUp && !ranThisLaunch) return true;
    const auto elapsed = unixNow() - std::max(lastRun(), ranAt);
    return elapsed < 0 || elapsed >= config.hours * 3600LL;
}
Options options() {
    Options o; o.state = fs::weakly_canonical(state);
    for (const auto& path : SongCore::API::Loading::GetRootCustomLevelPaths()) {
        if (!fs::is_directory(path)) continue;
        auto root = fs::canonical(path);
        if (std::find(o.roots.begin(), o.roots.end(), root) == o.roots.end()) o.roots.push_back(root);
    }
    o.playlistRoots = {fs::weakly_canonical("/sdcard/ModData/com.beatgames.beatsaber/Mods/PlaylistManager/Playlists")};
#ifdef QLS_DEVICE_VALIDATION
    if (useFixtures) {
        auto fixture = fs::canonical("/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestLibrarySyncValidation");
        o.roots = {fixture / "maps"}; o.playlistRoots = {fixture / "playlists"};
        o.state = fixture / "state"; o.reserveBytes = 0;
    }
#endif
    return o;
}
void finishSession() {
    // Only the joined worker calls this.
    busy = false;
    libraryLease.reset();
    nextCheck = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    setStatus(outcome);
    try { saveRuntime(); } catch (...) {}
}
// Looked up per file: the compressor is optional and may load after this mod.
std::optional<std::string> readCompressedMap(const fs::path& file) {
    using Sink = void (*)(void*, const char*, std::size_t);
    auto* compressor = dlopen("libquest-map-compressor.so", RTLD_NOW | RTLD_NOLOAD);
    if (!compressor) return std::nullopt;
    auto read = reinterpret_cast<int (*)(const char*, Sink, void*)>(dlsym(compressor, "QMC_ReadMapFile"));
    dlclose(compressor);
    std::string data;
    const Sink sink = [](void* context, const char* bytes, std::size_t size) { static_cast<std::string*>(context)->assign(bytes, size); };
    if (!read || !read(file.c_str(), sink, &data)) return std::nullopt;
    return data;
}
// PlaylistCore Fast caches playlists; make the next song reload see the files
// this mod rewrote. Standard PlaylistCore reloads them anyway.
void preparePlaylistRefresh() {
    auto* library = dlopen("libplaylistcore.so", RTLD_NOW | RTLD_NOLOAD);
    if (library) {
        auto fn = reinterpret_cast<void(*)()>(dlsym(library, "PlaylistCoreFast_InvalidateForNextRefresh"));
        if (fn) fn();
        dlclose(library);
    }
}
void closeNotice() {
    if (notice) UnityEngine::Object::Destroy(notice->get_gameObject());
    notice = nullptr; noticeLabel = nullptr; noticeCount = 0;
}
void dismissNotice() { noticeReady = false; freshMaps = 0; closeNotice(); }
void songsWillRefresh() {
    if (playlistsChanged.exchange(false)) preparePlaylistRefresh();
    dismissNotice(); // whoever asked for it, this reload brings the new maps in
}
// BSML builds a floating screen out of the menu's input objects, and doing it
// while the game was still loading crashed it. So the notice waits until the main
// menu has been on screen for a moment, which also keeps it off every other screen.
bool onMainMenu() {
    static std::chrono::steady_clock::time_point since{}, looked{};
    const auto now = std::chrono::steady_clock::now();
    bool visible = false;
    for (auto menu : UnityEngine::Resources::FindObjectsOfTypeAll<GlobalNamespace::MainMenuViewController*>())
        if (menu && menu->get_gameObject()->get_activeInHierarchy()) visible = true;
    // Looks more than a moment apart say nothing about the time in between.
    if (!visible || now - looked > std::chrono::seconds(2)) since = now;
    looked = now;
    return visible && now - since >= std::chrono::seconds(2);
}
// The only thing that shows up by itself: a small panel on the main menu, never
// during a song, that leaves reloading up to the user.
void updateNotice() {
    if (!config.notify || !noticeReady || hold || !onMainMenu()) {
        if (notice) notice->get_gameObject()->SetActive(false);
        return;
    }
    if (!notice) {
        noticeLabel = nullptr; noticeCount = 0;
        notice = BSML::Lite::CreateFloatingScreen({80.0f, 24.0f}, {0.0f, 3.0f, 4.2f}, {-18.0f, 0.0f, 0.0f}, 0.0f, true, false);
        auto* group = BSML::Lite::CreateVerticalLayoutGroup(notice->get_transform());
        group->set_childAlignment(UnityEngine::TextAnchor::MiddleCenter); group->set_spacing(2);
        noticeLabel = BSML::Lite::CreateText(group->get_transform(), "", TMPro::FontStyles::Normal, 3.6f);
        noticeLabel->set_alignment(TMPro::TextAlignmentOptions::Center);
        auto* row = BSML::Lite::CreateHorizontalLayoutGroup(group->get_transform());
        row->set_spacing(3);
        BSML::Lite::CreateUIButton(row->get_transform(), "Reload songs", [] {
            dismissNotice();
            preparePlaylistRefresh(); playlistsChanged = false;
            SongCore::API::Loading::RefreshSongs(false);
        });
        BSML::Lite::CreateUIButton(row->get_transform(), "Later", [] { dismissNotice(); });
    }
    notice->get_gameObject()->SetActive(true);
    if (const int count = freshMaps; count != noticeCount && noticeLabel) {
        noticeLabel->set_text("Library Sync: " + std::to_string(count) + (count == 1 ? " new map ready" : " new maps ready"));
        noticeCount = count;
    }
}
void checkOtherManagers() {
#ifdef QLS_DEVICE_VALIDATION
    if (useFixtures) return;
#endif
    auto* compressor = dlopen("libquest-map-compressor.so", RTLD_NOW | RTLD_NOLOAD);
    if (!compressor) return;
    auto protocol = reinterpret_cast<int(*)()>(dlsym(compressor, "QMC_LibraryMutationProtocol"));
    const bool sharedLock = protocol && protocol() == 1;
    dlclose(compressor);
    if (sharedLock) return;
    const auto directory = state.parent_path() / "QuestMapCompressor";
    auto read = [&](const char* name) {
        auto path = directory / name;
        return fs::exists(path) ? Json::parse(readText(path, 1024 * 1024)) : Json();
    };
    if (!compressorAllowsMaintenance(read("pending-compression.json"), read("config.json")))
        throw std::runtime_error("Waiting for Map Compressor to finish.");
}
void waitRetry(unsigned seconds) {
    for (unsigned i = 0; i < seconds * 10 && !cancelled; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}
std::shared_ptr<void> acquireLibrary() {
    unsigned attempt = 0;
    while (!cancelled) {
        try {
            checkOtherManagers();
            auto lease = tryLibraryMutation(fs::path(libraryMutationLockPath));
            if (lease) return lease;
            if (attempt % 15 == 0) setStatus("Waiting for the other map manager to finish...");
        } catch (const std::exception& e) { if (attempt % 15 == 0) setStatus(e.what()); }
        ++attempt; waitRetry(2);
    }
    throw std::runtime_error("Cancelled");
}
void saveReport(const fs::path& directory, const Json& report) {
    try { storage::writeJson(directory / "last-report.json", report); }
    catch (const std::exception& e) { logger.warn("Cannot save the report: {}", e.what()); }
}
// manual: the user pressed a button, so keep downloading even if the headset
// sleeps. Automatic and resumed work never keeps the device awake.
void start(const std::string& mode, bool manual, bool resume = false, bool verifyOnly = false, bool recoveryOnly = false) {
    if (busy.exchange(true)) return;
    try {
        if (worker.thread.joinable()) worker.thread.join();
        auto opt = options();
        if (opt.roots.empty()) throw std::runtime_error("SongCore has not loaded the map folders yet.");
        fs::create_directories(opt.state);
        cancelled = false; finished = false;
        outcome.clear(); currentTask.reset();
        opt.verifyOnly = verifyOnly;
        if (manual && !verifyOnly) CrashGuard(opt.state).forget();
        const auto pause = [] {
            while ((hold || away) && !cancelled) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        };
        opt.pause = pause;
        opt.beforeMutation = [pause] {
            pause();
            if (cancelled) throw std::runtime_error("Cancelled before changing the library");
        };
        opt.installed = [](const std::string& hash, long long stageMs, long long commitMs) {
            ++freshMaps;
            logger.info("Installed {} (extract {} ms, publish {} ms)", hash, stageMs, commitMs);
        };
#ifdef QLS_DEVICE_VALIDATION
        opt.boundary = [last = std::make_shared<std::chrono::steady_clock::time_point>()](const std::string& point) {
            const auto now = std::chrono::steady_clock::now();
            logger.info("Step {} +{} ms", point, std::chrono::duration_cast<std::chrono::milliseconds>(now - *last).count());
            *last = now;
        };
#endif
        if (!verifyOnly && !recoveryOnly) {
            currentTask = resume ? std::make_shared<Task>(opt) : Task::create(opt, mode);
            markRun();
        }
        setStatus(verifyOnly ? "Checking without changing any map." : recoveryOnly ? "Finishing an interrupted change..." : "Syncing in the background. You can play as usual.");
        auto task = currentTask;
        worker.thread = std::thread([opt, task, manual, recoveryOnly, verifyOnly] {
            // Background work: never compete with the game's own threads.
            setpriority(PRIO_PROCESS, 0, 10);
            try {
                RuntimeTelemetry telemetry;
                std::unique_ptr<android::Awake> awake;
                if (manual) {
                    try { awake = std::make_unique<android::Awake>(); wakeHeld = true; }
                    catch (const std::exception& e) { logger.warn("Wake lock unavailable: {}", e.what()); }
                }
                std::function<void(std::string)> progress = [task, shown = std::chrono::steady_clock::time_point{}](std::string text) mutable {
                    const auto now = std::chrono::steady_clock::now();
                    if (now - shown < std::chrono::milliseconds(250)) return;
                    shown = now;
                    if (task) text += "\n" + task->progressText();
                    setStatus(std::move(text), true);
                };
                if (recoveryOnly) {
                    libraryLease = acquireLibrary(); recover(opt); sweep(opt);
                    outcome = "Interrupted change finished.";
                } else if (verifyOnly) {
                    auto lease = acquireLibrary();
                    auto report = run(opt, false, cancelled, android::downloader(), progress);
                    saveReport(opt.state, report);
                    outcome = "Check finished. Updates: " + std::to_string(report["available_updates"].get<int>()) +
                        " · Duplicates: " + std::to_string(report["exact_duplicates"].get<int>()) +
                        " · Errors: " + std::to_string(report["errors"].size());
                } else {
                    unsigned delay = 30;
                    while (!cancelled && task->pending()) {
                        const auto before = task->doneCount();
                        std::string failure;
                        try {
                            auto lease = acquireLibrary();
                            task->pass(cancelled, android::downloader(), progress);
                            failure = task->lastError();
                        } catch (const std::exception& e) { failure = e.what(); }
                        if (freshMaps > 0) noticeReady = true;
                        if (cancelled || !task->pending()) break;
                        if (task->doneCount() > before) delay = 30;
                        setStatus("Some items are pending; retrying in " + std::to_string(delay) + " s." +
                            (failure.empty() ? "" : "\n" + failure.substr(0, 160)) + "\n" + task->progressText());
                        const bool rest = delay > 60 && awake;
                        if (rest) { awake.reset(); wakeHeld = false; }
                        waitRetry(delay);
                        if (rest && !cancelled) try { awake = std::make_unique<android::Awake>(); wakeHeld = true; } catch (const std::exception&) {}
                        delay = std::min(delay * 2, 600U);
                    }
                    const auto result = task->snapshot();
                    const auto noSpace = postponedItems(result, "space"), nextStart = postponedItems(result, "restart");
                    auto errors = Json::object(); // task.json has them all
                    for (const auto& [id, item] : result.at("items").items()) if (item.contains("error") && errors.size() < 50) errors[id] = item.at("error");
                    saveReport(opt.state, {{"summary", describeProgress(result)}, {"next_start", nextStart}, {"errors", std::move(errors)}});
                    outcome = std::string(result.at("status") == "cancelled" ? "Sync cancelled." : "Sync finished.") +
                        "\n" + describeProgress(result) +
                        (noSpace ? "\nNot enough space: free some storage and press Sync now." : "") +
                        (nextStart ? "\nThe rest updates after restarting the game, once the replaced versions are deleted." : "") +
                        (freshMaps > 0 ? "\nNew maps appear after reloading songs or restarting." : "");
                }
            } catch (const std::exception& e) {
                outcome = std::string(cancelled ? "Sync stopped. " : "Sync will continue later. ") + e.what();
                logger.error("Library sync stopped: {}", e.what());
            } catch (...) { outcome = "Unexpected error; progress is kept."; }
            if (task) playlistsChanged = true;
            if (freshMaps > 0) noticeReady = true;
            wakeHeld = false; finished = true;
        });
    } catch (const std::exception& e) {
        outcome = e.what(); finishSession();
        // Whatever it is (usually no space to write), it will not be over in seconds.
        nextCheck = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    }
}
void cancel() {
    try {
        // Persist the user's cancellation before stopping the thread; future
        // item checkpoints retain this terminal status under the same mutex.
        if (currentTask && currentTask->pending()) currentTask->cancel();
        else if (!busy && pendingTask(options())) { Task task(options()); task.cancel(); }
        cancelled = true;
        markRun(); // the next automatic run waits a whole interval
        setStatus(busy ? "Cancelling..." : "Nothing is running.");
    } catch (const std::exception& e) {
        cancelled = true; setStatus(std::string("Work stopped, but the cancellation could not be saved: ") + e.what());
    }
}
void scheduleUnscaled(std::chrono::milliseconds delay, std::function<void()> action) {
    // Menus/results may leave Unity's scaled deltaTime at zero. Re-arm on a
    // fresh frame so ScheduleUntil is not mutated from its own callback.
    BSML::MainThreadScheduler::ScheduleNextFrame([delay, action = std::move(action)] {
        auto deadline = std::chrono::steady_clock::now() + delay;
        BSML::MainThreadScheduler::ScheduleUntil([deadline] { return std::chrono::steady_clock::now() >= deadline; }, action);
    });
}
void schedule() {
    const auto now = std::chrono::steady_clock::now();
    // Wait until the game has finished loading songs and settled in the menu.
    if (!SongCore::API::Loading::AreSongsLoaded() || SongCore::API::Loading::AreSongsRefreshing()) songsBusyAt = now;
    if (busy || hold || now - songsBusyAt < std::chrono::seconds(20) || now < nextCheck) return;
    nextCheck = now + std::chrono::seconds(30);
    const auto opt = options();
    if (pendingTask(opt)) start("", false, true);
    else if (due()) start(config.mode(), false);
    else if (!std::exchange(tidied, true) && leftovers(opt)) start("", false, false, false, true);
}
void tick() {
    try {
        auto game = UnityEngine::SceneManagement::SceneManager::GetSceneByName("GameCore");
        hold = game.IsValid() || SongCore::API::Loading::AreSongsRefreshing();
        if (finished.exchange(false)) {
            if (worker.thread.joinable()) worker.thread.join();
            finishSession();
        }
        schedule();
        updateNotice();
        if (activeView && label && activeView->get_gameObject()->get_activeInHierarchy()) {
            std::lock_guard guard(statusMutex);
            static uint64_t shown = 0; static HMUI::CurvedTextMeshPro* target = nullptr;
            if (shown != progressSequence || target != label) { label->set_text(status); shown = progressSequence; target = label; }
        }
#ifdef QLS_DEVICE_VALIDATION
        if (fs::remove(state / "open-settings-once"))
            if (auto* reg = BSML::MainMenuRegistration::get_registration("Library Sync")) reg->Present();
        const auto request = state / "validation-request.json";
        if (fs::exists(request)) {
            auto command = Json::parse(readText(request));
            auto action = command.at("action").get<std::string>();
            fs::remove(request);
            if (action == "ui_snapshot" || action == "ui_click" || action == "lock_probe") {
                Json result{{"id", command.value("id", std::string())}, {"ok", false}};
                try {
                    if (action == "lock_probe") {
                        const fs::path file(libraryMutationLockPath);
                        auto first = tryLibraryMutation(file);
                        const bool excluded = first && !tryLibraryMutation(file); first.reset();
                        result["result"] = {{"excluded", excluded}, {"reacquired", bool(tryLibraryMutation(file))}};
                    } else result["result"] = validation::command(command);
                    result["ok"] = true;
                }
                catch (const std::exception& e) { result["error"] = e.what(); }
                storage::writeJson(fs::weakly_canonical(state) / "validation-ui-result.json", result);
            } else if (action == "cancel") {
                if (cancelButton) cancelButton->get_onClick()->Invoke(); else cancel();
            } else if (!busy && (action == "verify" || action == "playlists" || action == "maps" || action == "both")) {
                useFixtures = command.value("fixtures", true);
                if (useFixtures) storage::writeJson(fs::weakly_canonical(state) / "validation-fixture-scope.json", {{"enabled", true}});
                else fs::remove(state / "validation-fixture-scope.json");
                if (action == "verify") start("maps", true, false, true); else start(action, true);
            }
        }
#endif
    } catch (const std::exception& e) {
        // A UI/diagnostic failure must not release the running worker's exclusion.
        nextCheck = std::chrono::steady_clock::now() + std::chrono::minutes(5);
        setStatus(e.what()); logger.error("Library Sync update failed: {}", e.what());
    } catch (...) { logger.error("Library Sync update failed with unknown exception");
    }
    scheduleUnscaled(std::chrono::milliseconds(500), tick);
}
void syncNow() {
    if (busy) return setStatus("A sync is already running.");
    try {
        if (pendingTask(options())) return start("", true, true);
        if (config.mode().empty()) return setStatus("Turn on playlists or map updates.");
        start(config.mode(), true);
    } catch (const std::exception& e) { setStatus(e.what()); }
}
void activate(HMUI::ViewController* view, bool first, bool, bool) {
    activeView = view;
    if (!first) return;
    auto size = [](auto* component, float height) {
        auto go = component->get_gameObject();
        auto* layout = go->template GetComponent<UnityEngine::UI::LayoutElement*>();
        if (!layout) layout = go->template AddComponent<UnityEngine::UI::LayoutElement*>();
        layout->set_minHeight(height); layout->set_preferredHeight(height); layout->set_flexibleHeight(0);
    };
    auto* group = BSML::Lite::CreateVerticalLayoutGroup(view->get_transform());
    group->get_gameObject()->GetComponent<UnityEngine::UI::ContentSizeFitter*>()->set_enabled(false);
    group->set_childAlignment(UnityEngine::TextAnchor::UpperCenter); group->set_spacing(1);
    group->set_childControlHeight(true); group->set_childForceExpandHeight(false);
    auto rect = group->get_rectTransform(); rect->set_anchorMin({0.5f, 0.5f}); rect->set_anchorMax({0.5f, 0.5f});
    rect->set_pivot({0.5f, 0.5f}); rect->set_anchoredPosition({0, 0}); rect->set_sizeDelta({110, 80});
    auto parent = group->get_transform();
    label = BSML::Lite::CreateText(parent, "", TMPro::FontStyles::Normal, 2.8f);
    label->set_alignment(TMPro::TextAlignmentOptions::Center); size(label, 18);
    BSML::Lite::CreateToggle(parent, "Sync automatically", config.automatic, [](bool value) { config.automatic = value; saveConfig(); });
    BSML::Lite::CreateToggle(parent, "Playlists and their new maps", config.playlists, [](bool value) { config.playlists = value; saveConfig(); });
    BSML::Lite::CreateToggle(parent, "Update installed maps", config.maps, [](bool value) { config.maps = value; saveConfig(); });
    BSML::Lite::CreateToggle(parent, "Notify in the menu when done", config.notify, [](bool value) { config.notify = value; saveConfig(); });
    BSML::Lite::CreateIncrementSetting(parent, "Every how many hours (0 = at launch)", 0, 6.0f, static_cast<float>(config.hours), 0.0f, 168.0f,
        [](float value) { config.hours = static_cast<int>(value); saveConfig(); });
    auto* row = BSML::Lite::CreateHorizontalLayoutGroup(parent);
    row->set_spacing(2); size(row, 9);
    BSML::Lite::CreateUIButton(row->get_transform(), "Sync now", syncNow);
    BSML::Lite::CreateUIButton(row->get_transform(), "Check", [] { start("maps", true, false, true); });
    auto* stop = BSML::Lite::CreateUIButton(row->get_transform(), "Cancel", cancel);
#ifdef QLS_DEVICE_VALIDATION
    cancelButton = stop;
#else
    static_cast<void>(stop);
#endif
    logger.info("Library Sync interface created");
}
}
extern "C" __attribute__((visibility("default"))) void setup(CModInfo* info) noexcept { *info = CModInfo{"quest-library-sync", QLS_VERSION, 0}; }
extern "C" __attribute__((visibility("default"))) void late_load() noexcept {
    try {
#if QLS_GAME_GENERATION >= 4503
        il2cpp_functions::initialize();
#else
        il2cpp_functions::Init();
#endif
        std::string version = UnityEngine::Application::get_version();
        if (!version.starts_with(std::string(QLS_GAME_VERSION).substr(0, 6))) { logger.error("Unsupported game version {}", version); return; }
        fs::create_directories(state);
        // Songs are not loaded yet: the only safe moment to remove old revisions.
        try {
            if (auto lease = tryLibraryMutation(fs::path(libraryMutationLockPath))) {
                const auto removed = applyRetirements(fs::weakly_canonical(state));
                if (removed) logger.info("Removed {} replaced map revisions", removed);
            }
        } catch (const std::exception& e) { logger.warn("Old revisions kept: {}", e.what()); }
        try { android::initialize(); } catch (const std::exception& e) { logger.warn("Android wake initialization failed: {}", e.what()); }
#ifdef QLS_DEVICE_VALIDATION
        useFixtures = fs::exists(state / "validation-fixture-scope.json");
#endif
        loadConfig();
        try {
            const auto last = Json::parse(readText(state / "last-report.json", 64ULL * 1024 * 1024));
            if (last.contains("items")) status = "Last sync:\n" + describeProgress(last); // up to 0.5
            else if (last.contains("summary")) status = "Last sync:\n" + last.at("summary").get<std::string>();
            catchUp = last.value("next_start", 0) > 0;
        } catch (const std::exception&) {}
        setCompressedMapReader(readCompressedMap);
        BSML::Init();
        songsBusyAt = std::chrono::steady_clock::now();
        SongCore::API::Loading::GetSongsWillRefreshEvent() += {songsWillRefresh};
        BSML::Events::onGameDidRestart += [] { activeView = nullptr; label = nullptr; notice = nullptr; noticeLabel = nullptr; noticeCount = 0; };
        BSML::Register::RegisterMainMenuViewControllerMethod("Library Sync", "Library Sync", "Keeps playlists and maps up to date in the background", activate);
        const std::string built = QLS_GAME_VERSION;
        bsqm::registerUpdateNotice("quest-library-sync", "Quest Library Sync", QLS_VERSION, built.substr(0, built.find('_')).c_str());
        saveRuntime(); tick(); logger.info("Quest Library Sync {} for {} loaded", QLS_VERSION, QLS_GAME_VERSION);
    } catch (const std::exception& e) { logger.error("Cannot initialize Library Sync: {}", e.what()); }
    catch (...) { logger.error("Cannot initialize Library Sync"); }
}
