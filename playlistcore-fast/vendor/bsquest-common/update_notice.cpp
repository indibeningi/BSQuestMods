// Every mod compiles its own copy. The first one to register coordinates the
// check; the others only add their version to a process environment variable,
// so no mod depends on another one and no library exports anything new.
#include "update_notice.hpp"
#include "update_policy.hpp"

#include "scotland2/shared/modloader.h"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML/Components/ModalView.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "GlobalNamespace/MainMenuViewController.hpp"
#include "HMUI/CurvedTextMeshPro.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/RectTransform.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/TextAnchor.hpp"
#include "UnityEngine/UI/Button.hpp"
#include "UnityEngine/UI/ContentSizeFitter.hpp"
#include "UnityEngine/UI/HorizontalLayoutGroup.hpp"
#include "UnityEngine/UI/LayoutElement.hpp"
#include "UnityEngine/UI/VerticalLayoutGroup.hpp"
#include "TMPro/TextAlignmentOptions.hpp"

#include <android/log.h>
#include <jni.h>
#include <sys/stat.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <thread>

#ifndef BSQM_UPDATE_URL
#define BSQM_UPDATE_URL "https://raw.githubusercontent.com/indibeningi/BSQuestMods/main/updates.txt"
#endif
#ifndef BSQM_RELEASES_URL
#define BSQM_RELEASES_URL "github.com/indibeningi/BSQuestMods/releases"
#endif

namespace bsqm {
namespace {
using Clock = std::chrono::steady_clock;

constexpr const char* registryVariable = "BSQM_MODS";
constexpr const char* coordinatorVariable = "BSQM_UPDATE_COORDINATOR";
#define BSQM_DIRECTORY "/sdcard/ModData/com.beatgames.beatsaber/Mods/BSQuestMods"
constexpr const char* stateFile = BSQM_DIRECTORY "/update-notice.txt";
constexpr const char* disableFile = BSQM_DIRECTORY "/disable-update-check"; // user opt-out
constexpr const char* overrideFile = BSQM_DIRECTORY "/updates-override.txt"; // tries the dialog offline

void note(const char* message, const char* detail = "") {
    __android_log_print(ANDROID_LOG_INFO, "BSQMUpdate", "%s%s", message, detail);
}

bool exists(const char* path) {
    struct stat info{};
    return ::stat(path, &info) == 0;
}

std::string readSmall(const char* path) {
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path, "rb"), std::fclose);
    if (!file) return {};
    std::string text(policy::maximumManifestBytes, '\0');
    text.resize(std::fread(text.data(), 1, text.size(), file.get()));
    return text;
}

void saveState(const policy::State& state) {
    ::mkdir("/sdcard/ModData/com.beatgames.beatsaber/Mods", 0775);
    ::mkdir(BSQM_DIRECTORY, 0775);
    const std::string temporary = std::string(stateFile) + ".tmp";
    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) return note("Cannot save the notice state");
    const auto text = policy::serialize(state);
    const bool written = std::fwrite(text.data(), 1, text.size(), file) == text.size();
    if (std::fclose(file) != 0 || !written || std::rename(temporary.c_str(), stateFile) != 0)
        note("Cannot save the notice state");
}

std::string today() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    if (!localtime_r(&now, &local)) return {};
    char text[16]{};
    return std::strftime(text, sizeof(text), "%Y-%m-%d", &local) ? std::string(text) : std::string();
}

struct Fetch {
    std::atomic_bool done{false};
    std::string manifest; // written before done, read after it
};

// Plain HTTPS GET through Android, on its own thread: a slow or missing network
// never touches a game thread.
void download(Fetch& result) {
    JNIEnv* env = nullptr;
    bool attached = false;
    if (!modloader_jvm) return;
    if (modloader_jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (modloader_jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    }
    [&] {
        if (env->PushLocalFrame(64) != 0) return;
        const auto failed = [env] {
            if (!env->ExceptionCheck()) return false;
            env->ExceptionClear();
            return true;
        };
        if (exists(overrideFile)) {
            result.manifest = readSmall(overrideFile);
        } else [&] {
            const auto urlClass = env->FindClass("java/net/URL");
            if (failed() || !urlClass) return;
            const auto address = env->NewStringUTF(BSQM_UPDATE_URL);
            if (failed()) return;
            const auto url = env->NewObject(urlClass, env->GetMethodID(urlClass, "<init>", "(Ljava/lang/String;)V"), address);
            if (failed() || !url) return;
            const auto connection = env->CallObjectMethod(url, env->GetMethodID(urlClass, "openConnection", "()Ljava/net/URLConnection;"));
            if (failed() || !connection) return;
            const auto type = env->FindClass("java/net/HttpURLConnection");
            if (failed() || !type || !env->IsInstanceOf(connection, type)) return;
            env->CallVoidMethod(connection, env->GetMethodID(type, "setConnectTimeout", "(I)V"), 8000);
            env->CallVoidMethod(connection, env->GetMethodID(type, "setReadTimeout", "(I)V"), 8000);
            env->CallVoidMethod(connection, env->GetMethodID(type, "setInstanceFollowRedirects", "(Z)V"), JNI_FALSE);
            env->CallVoidMethod(connection, env->GetMethodID(type, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V"),
                                env->NewStringUTF("User-Agent"), env->NewStringUTF("BSQuestMods-UpdateCheck"));
            if (failed()) return;
            const auto status = env->CallIntMethod(connection, env->GetMethodID(type, "getResponseCode", "()I"));
            if (!failed() && status == 200) {
                const auto stream = env->CallObjectMethod(connection, env->GetMethodID(type, "getInputStream", "()Ljava/io/InputStream;"));
                if (failed() || !stream) return;
                const auto streamClass = env->FindClass("java/io/InputStream");
                const auto read = env->GetMethodID(streamClass, "read", "([B)I");
                const auto buffer = env->NewByteArray(4096);
                if (failed() || !buffer) return;
                std::string body;
                for (const auto deadline = Clock::now() + std::chrono::seconds(30);;) {
                    const auto count = env->CallIntMethod(stream, read, buffer);
                    if (failed() || Clock::now() > deadline) return;
                    if (count < 0) break;
                    if (body.size() + count > policy::maximumManifestBytes) return;
                    const auto offset = body.size();
                    body.resize(offset + count);
                    env->GetByteArrayRegion(buffer, 0, count, reinterpret_cast<jbyte*>(body.data() + offset));
                }
                env->CallVoidMethod(stream, env->GetMethodID(streamClass, "close", "()V"));
                failed();
                result.manifest = std::move(body);
            }
            env->CallVoidMethod(connection, env->GetMethodID(type, "disconnect", "()V"));
            failed();
        }();
        env->PopLocalFrame(nullptr);
    }();
    if (attached) modloader_jvm->DetachCurrentThread();
}

struct Notice {
    std::vector<policy::Installed> mods;
    std::shared_ptr<Fetch> fetch;
    Clock::time_point nextLook{}, menuSince{};
    GlobalNamespace::MainMenuViewController* menu = nullptr; // only valid within one frame
};

// The notice appears only over the main menu, after it has been still a moment.
bool menuSettled(Notice& notice) {
    const auto now = Clock::now();
    if (now < notice.nextLook) return false;
    notice.nextLook = now + std::chrono::seconds(1);
    notice.menu = nullptr;
    for (auto candidate : UnityEngine::Resources::FindObjectsOfTypeAll<GlobalNamespace::MainMenuViewController*>()) {
        if (candidate && candidate->get_gameObject()->get_activeInHierarchy()) notice.menu = candidate;
    }
    if (!notice.menu) {
        notice.menuSince = {};
        return false;
    }
    if (notice.menuSince == Clock::time_point{}) notice.menuSince = now;
    if (now - notice.menuSince < std::chrono::seconds(3)) return false;
    notice.nextLook = {};
    return true;
}

void resize(UnityEngine::Component* component, float width, float height) {
    auto object = component->get_gameObject();
    UnityW<UnityEngine::UI::LayoutElement> element = object->GetComponent<UnityEngine::UI::LayoutElement*>();
    if (!element) element = object->AddComponent<UnityEngine::UI::LayoutElement*>();
    element->set_minHeight(height);
    element->set_preferredHeight(height);
    element->set_flexibleHeight(0);
    element->set_minWidth(width);
    element->set_preferredWidth(width);
    element->set_flexibleWidth(0);
}

void show(const Notice& notice) {
    const auto day = today();
    auto state = policy::parseState(readSmall(stateFile));
    const auto updates = policy::pending(notice.mods, policy::parseManifest(notice.fetch->manifest), state, day);
    if (updates.empty() || !notice.menu) return;

    const float textHeight = 14 + 4.5f * updates.size();
    auto* modal = BSML::Lite::CreateModal(notice.menu->get_transform(), UnityEngine::Vector2{96, textHeight + 26}, [day] {
        // Tapping outside counts as OK: the notice never traps the player.
        auto saved = policy::parseState(readSmall(stateFile));
        saved.acknowledged = day;
        saveState(saved);
    });
    auto* column = BSML::Lite::CreateVerticalLayoutGroup(modal->get_transform());
    column->get_gameObject()->GetComponent<UnityEngine::UI::ContentSizeFitter*>()->set_enabled(false);
    column->set_childAlignment(UnityEngine::TextAnchor::MiddleCenter);
    column->set_spacing(1.5f);
    column->set_childControlWidth(true);
    column->set_childControlHeight(true);
    column->set_childForceExpandWidth(false);
    column->set_childForceExpandHeight(false);
    auto rect = column->get_rectTransform();
    rect->set_anchorMin({0.5f, 0.5f});
    rect->set_anchorMax({0.5f, 0.5f});
    rect->set_pivot({0.5f, 0.5f});
    rect->set_anchoredPosition({0, 0});
    rect->set_sizeDelta({92, textHeight + 22});

    std::string text = "<b>Update available</b>\n";
    for (const auto& update : updates) text += "\n" + update.name + "  " + update.current + " -> " + update.latest;
    text += std::string("\n\n") + BSQM_RELEASES_URL;
    auto* label = BSML::Lite::CreateText(column->get_transform(), text, TMPro::FontStyles::Normal, 3.2f);
    label->set_alignment(TMPro::TextAlignmentOptions::Center);
    resize(label, 90, textHeight);

    auto* ok = BSML::Lite::CreateUIButton(column->get_transform(), "OK", [modal, day] {
        auto saved = policy::parseState(readSmall(stateFile));
        saved.acknowledged = day;
        saveState(saved);
        modal->Hide();
    });
    resize(ok, 30, 8);
    auto* skip = BSML::Lite::CreateUIButton(column->get_transform(),
        "Don't show again for this update", [modal, updates] {
        auto saved = policy::parseState(readSmall(stateFile));
        for (const auto& update : updates) saved.skipped[update.id] = update.latest;
        saveState(saved);
        modal->Hide();
    });
    resize(skip, 80, 8);
    modal->Show();
    note("Update notice shown");
}

void begin() {
    try {
        if (exists(disableFile)) return note("Update check disabled by the user");
        const auto day = today();
        if (!day.empty() && policy::parseState(readSmall(stateFile)).acknowledged == day) return;
        const char* registry = std::getenv(registryVariable);
        auto notice = std::make_shared<Notice>();
        notice->mods = policy::parseRegistry(registry ? registry : "");
        if (notice->mods.empty()) return;
        notice->fetch = std::make_shared<Fetch>();
        std::thread([fetch = notice->fetch] {
            try { download(*fetch); }
            catch (...) { note("Update check failed"); }
            fetch->done.store(true, std::memory_order_release);
        }).detach();
        BSML::MainThreadScheduler::ScheduleUntil(
            [notice] {
                try {
                    if (!notice->fetch->done.load(std::memory_order_acquire)) return false;
                    // Nothing to tell: stop looking for the menu.
                    if (policy::pending(notice->mods, policy::parseManifest(notice->fetch->manifest), {}, "").empty()) return true;
                    return menuSettled(*notice);
                } catch (...) {
                    notice->menu = nullptr;
                    return true;
                }
            },
            [notice] {
                try { show(*notice); }
                catch (...) { note("Cannot show the update notice"); }
            });
    } catch (const std::exception& error) {
        note("Update check unavailable: ", error.what());
    } catch (...) {
        note("Update check unavailable");
    }
}
}

void registerUpdateNotice(const char* id, const char* name, const char* version, const char* game) noexcept {
    try {
        const char* current = std::getenv(registryVariable);
        std::string registry = current ? current : "";
        registry += std::string(id) + '\t' + name + '\t' + version + '\t' + game + '\n';
        ::setenv(registryVariable, registry.c_str(), 1);
        if (std::getenv(coordinatorVariable)) return;
        ::setenv(coordinatorVariable, id, 1);
        // Next frame every other mod has registered too.
        BSML::MainThreadScheduler::ScheduleNextFrame(begin);
    } catch (...) {
        note("Cannot register for update notices: ", id);
    }
}
}
