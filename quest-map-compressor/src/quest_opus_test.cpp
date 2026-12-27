#include "quest_opus.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "GlobalNamespace/MediaAsyncLoader.hpp"
#include "System/Threading/Tasks/Task_1.hpp"
#include "System/AggregateException.hpp"
#include "UnityEngine/AudioSource.hpp"
#include "UnityEngine/AudioClip.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include <fstream>
#include <algorithm>
#include <memory>
#include <thread>

namespace qmc::quest {
namespace {
using Clip = UnityW<UnityEngine::AudioClip>;
using ClipTask = System::Threading::Tasks::Task_1<Clip>;
struct Test {
    std::atomic_bool cancelled{false};
    bool finished = false;
    UnityW<UnityEngine::GameObject> host;
    UnityW<UnityEngine::AudioSource> source;
    Clip clip;
    fs::path cache;
    Progress progress;
    std::function<void()> done;
    nlohmann::json report;
    void save() { try { std::ofstream file(cache / "test-report.json"); file << report.dump(2); } catch (...) {} }
    void stopAudio() {
        if (source) { source->Stop(); source->set_clip(nullptr); UnityEngine::Object::Destroy(source); source = nullptr; }
        if (clip) { UnityEngine::Object::Destroy(clip); clip = nullptr; }
    }
    void finish(const std::string& message) {
        if (finished) return;
        finished = true; stopAudio();
        report["message"] = message; save(); progress(message); done();
    }
};
std::shared_ptr<Test> active;
void pollTask(const std::shared_ptr<Test>& test, unsigned handle) {
    auto* task = reinterpret_cast<ClipTask*>(il2cpp_functions::gchandle_get_target(handle));
    if (!task->get_IsCompleted()) {
        BSML::MainThreadScheduler::ScheduleAfterTime(.1f, [test, handle] { pollTask(test, handle); });
        return;
    }
    struct Unpin { unsigned handle; ~Unpin() { il2cpp_functions::gchandle_free(handle); } } unpin{handle};
    try {
        if (task->get_IsFaulted() || task->get_IsCanceled()) {
            test->report["status"] = "load_failed";
            if (task->get_IsFaulted() && task->get_Exception())
                test->report["error"] = static_cast<std::string>(task->get_Exception()->ToString());
            test->finish("Opus failed to load. See test-report.json."); return;
        }
        Clip clip = task->get_Result();
        if (test->cancelled || test->finished) { if (clip) UnityEngine::Object::Destroy(clip); return; }
        if (!clip || !test->host || !test->host->get_activeInHierarchy()) {
            if (clip) UnityEngine::Object::Destroy(clip);
            test->finish("Prueba cancelada."); return;
        }
        test->clip = clip;
        test->source = test->host->AddComponent<UnityEngine::AudioSource*>();
        test->source->set_playOnAwake(false); test->source->set_loop(false);
        test->source->set_spatialBlend(0); test->source->set_volume(.8f); test->source->set_clip(clip);
        // Seeking exercises the resulting Unity clip and skips quiet introductions.
        const float start = std::min(30.f, clip->get_length() * .25f);
        test->source->set_time(start); test->source->Play();
        test->report["status"] = "playing"; test->report["unity_samples"] = clip->get_samples();
        test->report["unity_frequency"] = clip->get_frequency(); test->report["preview_start_seconds"] = start;
        test->save();
        test->progress("Opus cargado. Reproduciendo 30 s:\n" + test->report.value("map", std::string("")));
        BSML::MainThreadScheduler::ScheduleAfterTime(1.f, [test] {
            if (test->finished) return;
            const bool playing = test->source && test->source->get_isPlaying();
            test->report["unity_reports_playing"] = playing; test->save();
            if (!playing) { test->report["status"] = "playback_failed"; test->finish("Unity did not start the Opus audio."); }
        });
        BSML::MainThreadScheduler::ScheduleAfterTime(30.f, [test] {
            if (test->finished) return;
            test->report["status"] = "completed";
            test->finish("Prueba Opus completada. Original intacto.");
        });
    } catch (const std::exception& e) {
        test->report["status"] = "error"; test->report["error"] = e.what();
        test->finish(std::string("Prueba Opus: ") + e.what());
    }
}
}
void beginOpusTest(UnityEngine::GameObject* host, const fs::path& maps, const fs::path& cache,
                   int bitrate, Progress progress, std::function<void()> finished) {
    stopOpusTest();
    auto test = std::make_shared<Test>(); active = test;
    test->host = host; test->cache = cache; test->progress = std::move(progress); test->done = std::move(finished);
    test->progress("Picking a random map...");
    std::thread([test, maps, bitrate] {
        OpusTestSample sample; std::string error;
        try { sample = prepareOpusTest(maps, test->cache / "sample.egg", bitrate, test->cancelled, test->progress); }
        catch (const std::exception& e) { error = e.what(); }
        BSML::MainThreadScheduler::Schedule([test, sample, bitrate, error] {
            if (test->finished) return;
            if (!error.empty() || test->cancelled) { test->report["status"] = "error"; test->finish(error.empty() ? "Prueba cancelada." : error); return; }
            test->report = {{"map", sample.name}, {"original_path", sample.source.string()}, {"test_path", sample.output.string()},
                            {"bitrate_kbps", bitrate}, {"original_bytes", sample.originalBytes}, {"opus_bytes", sample.opusBytes},
                            {"duration_seconds", sample.opusInfo.seconds}, {"original_unchanged", true}, {"status", "loading"}};
            test->save(); test->progress("Loading Opus copy:\n" + sample.name);
            try {
                // Exercise the real game's hooked loader, not a separate test decoder.
                auto* task = GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync(sample.output.string(), false);
                const auto handle = il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(task), false);
                pollTask(test, handle);
            } catch (const std::exception& e) { test->report["status"] = "error"; test->finish(e.what()); }
        });
    }).detach();
}
void stopOpusTest() {
    if (!active || active->finished) return;
    active->cancelled = true; active->report["status"] = "stopped";
    active->finish("Prueba Opus detenida. Original intacto.");
}
}
