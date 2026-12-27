#include "compressor.hpp"
#include "quest_opus.hpp"
#include "pcm_buffer.hpp"
#include "opus_stream.hpp"
#include "memory_audio.hpp"
#include "quest_virtual.hpp"
#include "main_thread_call.hpp"
#include "quest_audio_lifecycle.hpp"
#include "custom-types/shared/delegate.hpp"
#include "custom-types/shared/register.hpp"
#include "GlobalNamespace/FileSystemPreviewMediaData.hpp"
#include <condition_variable>
#include <deque>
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
#include "paper2_scotland2/shared/logger.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "GlobalNamespace/MediaAsyncLoader.hpp"
#include "System/Threading/Tasks/TaskCompletionSource_1.hpp"
#include "System/Threading/Tasks/Task.hpp"
#include "System/Threading/Tasks/TaskCreationOptions.hpp"
#include "System/Exception.hpp"
#include "UnityEngine/AudioClip.hpp"
#include "UnityEngine/Object.hpp"
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

#if QMC_GAME_GENERATION >= 4503
#define QMC_MAKE_ADDRESS_HOOK(name, result, ...) MAKE_HOOK(name, (static_cast<void*>(nullptr)), result, __VA_ARGS__)
#else
#define QMC_MAKE_ADDRESS_HOOK(name, result, ...) MAKE_HOOK(name, nullptr, result, __VA_ARGS__)
#endif

namespace {
template<class T> Il2CppClass* managedClass() {
#if QMC_GAME_GENERATION >= 4503
    return i2c::class_of<T>();
#else
    return classof(T);
#endif
}
using ManagedHandle = decltype(il2cpp_functions::gchandle_new(static_cast<Il2CppObject*>(nullptr), false));
using Clip = UnityW<UnityEngine::AudioClip>;
using ClipTask = System::Threading::Tasks::Task_1<Clip>;
using Completion = System::Threading::Tasks::TaskCompletionSource_1<Clip>;
constexpr auto logger = Paper::ConstLoggerContext("QuestMapCompressor_Opus");
std::atomic_uint generation{0};
std::atomic_uint64_t uploadedBlocks{0},streamReads{0},streamSeeks{0},streamLoads{0},chunkLoads{0};
std::atomic_size_t pendingLoads{0};
thread_local bool creatingPreview=false;
struct AttachedThread {
    Il2CppThread* attached{};
    AttachedThread(){if(!il2cpp_functions::thread_current())attached=il2cpp_functions::thread_attach(il2cpp_functions::domain_get());}
    ~AttachedThread(){if(attached)il2cpp_functions::thread_detach(attached);}
};
struct OpusJob {
    ManagedHandle handle{},clipHandle{};
    qmc::fs::path path;
    unsigned epoch{};
    bool preview=false,stream=false;
    std::chrono::steady_clock::time_point requested{}; // set for a virtual map
    std::shared_ptr<qmc::PcmReservation> memory;
    // Set for a virtual map: the downloaded song. `path` then names the marker.
    qmc::SongCache::Bytes song;
    bool cancelled()const{return generation!=epoch;}
    Completion* completion()const{return reinterpret_cast<Completion*>(il2cpp_functions::gchandle_get_target(handle));}
    ~OpusJob(){if(handle)il2cpp_functions::gchandle_free(handle);if(clipHandle)il2cpp_functions::gchandle_free(clipHandle);}
};
void onUnity(const std::shared_ptr<OpusJob>& job,std::function<void()> action) {
    qmc::mainThreadCall([](auto work){BSML::MainThreadScheduler::ScheduleNextFrame(std::move(work));},
        [job]{return job->cancelled();},[job,action=std::move(action)] {
            if(job->cancelled())throw std::runtime_error("Opus load cancelled");
            action();
        },std::chrono::seconds(10),qmc::quest::activeAudioTime);
}
// Weak roots account for clips retained by the game without keeping them alive.
// Run collection on Unity: a destroyed native clip can still have a live managed
// wrapper. Waiting for its GC alone incorrectly exhausts the budget on browsing.
struct ClipBudget {ManagedHandle weak{};std::shared_ptr<qmc::PcmReservation> memory;std::shared_ptr<qmc::PcmStream> stream;bool errorReported=false;};
std::mutex clipBudgetMutex;
std::vector<ClipBudget> clipBudgets;
void collectClipBudgets() {
    std::lock_guard lock(clipBudgetMutex);
    std::erase_if(clipBudgets,[](auto& entry) {
        auto* clip=reinterpret_cast<UnityEngine::AudioClip*>(il2cpp_functions::gchandle_get_target(entry.weak));
        if(entry.stream && entry.stream->failed() && !entry.errorReported) {
            // erase_if must finish after freeing earlier weak handles. A
            // diagnostic allocation failure cannot leave its tail half-moved.
            try {
                logger.error("Streaming Opus audio failed after loading: {}",entry.stream->error());
                entry.errorReported=true;
            }catch(...){}
        }
        if(Clip(clip))return false;
        if(clip) {
            // A live wrapper with a dead native object proves Destroy finished.
            // GC alone does not prove that the native audio engine released it.
            if(entry.stream&&!entry.stream->retire())return false;
            if(entry.memory)entry.memory->release();
        }
        il2cpp_functions::gchandle_free(entry.weak);return true;
    });
}
void retainClipBudget(UnityEngine::AudioClip* clip,const std::shared_ptr<qmc::PcmReservation>& memory,
                      std::shared_ptr<qmc::PcmStream> stream={}) {
    const auto weak=il2cpp_functions::gchandle_new_weakref(reinterpret_cast<Il2CppObject*>(clip),false);
    if(!weak)throw std::runtime_error("Cannot track Opus clip memory");
    std::lock_guard lock(clipBudgetMutex);clipBudgets.push_back({weak,memory,std::move(stream)});
}
bool streamingCallbacksAvailable() {
    const auto* read=il2cpp_functions::class_get_method_from_name(managedClass<UnityEngine::AudioClip_PCMReaderCallback*>(),"Invoke",1);
    const auto* seek=il2cpp_functions::class_get_method_from_name(managedClass<UnityEngine::AudioClip_PCMSetPositionCallback*>(),"Invoke",1);
    return read&&read->methodPointer&&seek&&seek->methodPointer;
}
void decodeJob(const std::shared_ptr<OpusJob>& job) {
    try {
        if(job->cancelled())throw std::runtime_error("Opus load cancelled");
        const auto info=[&]() -> qmc::MemoryAudioInfo {
            if(job->song)return qmc::inspectMemoryAudio(job->song);
            const auto opus=qmc::inspectOpus(job->path);
            if(!qmc::opusPlaybackFits(opus))throw std::runtime_error("Opus exceeds playback memory limit");
            return {static_cast<std::uint32_t>(opus.samples),static_cast<unsigned>(opus.channels),48000};
        }();
        onUnity(job,[]{collectClipBudgets();});
        if(job->stream && streamingCallbacksAvailable()) {
            ++streamLoads;
            const qmc::StreamOptions streamOptions{.priority=job->preview?0u:1u};
            const auto cancelled=[job]{return job->cancelled();};
            auto stream=job->song?qmc::openMemoryStream(job->song,streamOptions,cancelled):qmc::openOpusStream(job->path,streamOptions,cancelled);
            struct RetireOnFailure {std::shared_ptr<qmc::PcmStream> stream;bool published=false;~RetireOnFailure(){if(!published)stream->retire();}} retiring{stream};
            if(stream->info().frames!=info.frames || stream->info().channels!=info.channels)
                throw std::runtime_error("Opus source changed while loading; try again");
            onUnity(job,[job,info,stream] {
                // The decoder worker owns the bounded buffers. Unity callbacks
                // only copy ready blocks and publish demand with atomics.
                auto* read=custom_types::MakeDelegate<UnityEngine::AudioClip_PCMReaderCallback*>(std::function<void(ArrayW<float>)>([stream](ArrayW<float> data){++streamReads;stream->read({data.begin(),data.size()});}));
                const auto readHandle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(read),false);
                struct Free {ManagedHandle value;~Free(){if(value)il2cpp_functions::gchandle_free(value);}} readRoot{readHandle};
                auto* seek=custom_types::MakeDelegate<UnityEngine::AudioClip_PCMSetPositionCallback*>(std::function<void(int)>([stream](int frame){++streamSeeks;stream->seek(frame);}));
                UnityEngine::AudioClip* clip=UnityEngine::AudioClip::Create(job->path.filename().string(),static_cast<int>(info.frames),info.channels,static_cast<int>(info.rate),true,read,seek);
                if(!clip)throw std::runtime_error("Unity could not allocate streaming Opus clip");
                job->clipHandle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(clip),false);
                retainClipBudget(clip,{},stream);
            });
            retiring.published=true;
        } else {
            ++chunkLoads;
            job->memory=std::make_shared<qmc::PcmReservation>(std::size_t(info.frames)*info.channels*sizeof(float));
            onUnity(job,[job,info] {
                UnityEngine::AudioClip* clip=UnityEngine::AudioClip::Create(job->path.filename().string(),static_cast<int>(info.frames),info.channels,static_cast<int>(info.rate),false);
                if(!clip)throw std::runtime_error("Unity could not allocate Opus clip");
                job->clipHandle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(clip),false);
                retainClipBudget(clip,job->memory);
            });
            const auto upload=[job,channels=info.channels](std::vector<float> block,std::size_t offset) {
                onUnity(job,[job,channels,offset,block=std::move(block)] {
                    auto* clip=reinterpret_cast<UnityEngine::AudioClip*>(il2cpp_functions::gchandle_get_target(job->clipHandle));
                    ArrayW<float> data(static_cast<il2cpp_array_size_t>(block.size()));
                    std::copy(block.begin(),block.end(),data.begin());
                    if(!clip||!clip->SetData(data,static_cast<int>(offset/channels)))throw std::runtime_error("Unity rejected Opus PCM data");
                    ++uploadedBlocks;
                });
            };
            const auto cancelled=[job]{return job->cancelled();};
            if(job->song)qmc::decodeMemoryChunks(job->song,qmc::opusPcmLimit,upload,cancelled);
            else qmc::decodeOpusChunks(job->path,qmc::opusPcmLimit,upload,cancelled);
        }
        onUnity(job,[job] {
            auto* clip=reinterpret_cast<UnityEngine::AudioClip*>(il2cpp_functions::gchandle_get_target(job->clipHandle));
            if(!Clip(clip))throw std::runtime_error("Opus clip was destroyed before loading completed");
            job->completion()->TrySetResult(Clip(clip));
            if(job->requested.time_since_epoch().count())logger.info("{} of a virtual map ready {} ms after the request",job->preview?"Preview":"Song",
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-job->requested).count());
        });
    }catch(...) {
        std::string error="Unexpected Opus load failure";
        try{throw;}catch(const std::exception& e){error=e.what();}catch(...){}
        if(job->cancelled())job->completion()->TrySetCanceled();
        else {
            logger.error("Opus load failed: {} ({})",job->path.string(),error);
            job->completion()->TrySetException(System::Exception::New_ctor(error));
        }
        // Destruction belongs to Unity, even when cancellation invalidates an upload.
        if(job->clipHandle)BSML::MainThreadScheduler::ScheduleNextFrame([job] {
            if(auto* clip=reinterpret_cast<UnityEngine::AudioClip*>(il2cpp_functions::gchandle_get_target(job->clipHandle)))
                if(Clip(clip))UnityEngine::Object::Destroy(clip);
        });
    }
}
class OpusQueue {
    std::mutex mutex;std::condition_variable changed;std::deque<std::shared_ptr<OpusJob>> jobs;
public:
    OpusQueue(){std::thread([this] {
        AttachedThread attached;
        for(;;) {
            std::shared_ptr<OpusJob> job;
            {std::unique_lock lock(mutex);changed.wait(lock,[&]{return !jobs.empty();});job=std::move(jobs.front());jobs.pop_front();pendingLoads=jobs.size();}
            decodeJob(job);
        }
    }).detach();}
    void push(std::shared_ptr<OpusJob> job) {
        std::lock_guard lock(mutex);
        std::erase_if(jobs,[](auto& old){if(!old->cancelled())return false;old->completion()->TrySetCanceled();return true;});
        // Preview Tasks belong to the game's reference-counted cache. Another
        // caller may still need an earlier selection, so do not cancel them.
        // Only queued metadata is retained here; PCM is allocated one job at a
        // time. Gameplay stays ahead of previews, and the newest preview goes
        // ahead of older previews without invalidating their cached Tasks.
        if(jobs.size()>=1024)throw std::runtime_error("Too many pending Opus loads; try again");
        const auto firstPreview=std::find_if(jobs.begin(),jobs.end(),[](const auto& pending){return pending->preview;});
        jobs.insert(firstPreview,std::move(job));pendingLoads=jobs.size();changed.notify_one();
    }
};
OpusQueue& opusQueue(){static auto* queue=new OpusQueue();return *queue;}
bool ready = false;
using TryDuration = bool(*)(const char*, float*);
using StoreDuration = void(*)(const char*, float);
TryDuration tryCachedDuration = nullptr;
StoreDuration storeDuration = nullptr;
struct LoadingAudio {
    std::shared_ptr<void> lease;
    ManagedHandle handle{};
    unsigned epoch{};
    ~LoadingAudio() { if (handle) il2cpp_functions::gchandle_free(handle); }
};
class AudioLoadMonitor {
    std::mutex mutex;std::condition_variable changed;std::vector<std::shared_ptr<LoadingAudio>> loads;
public:
    AudioLoadMonitor(){std::thread([this] {
        AttachedThread attached;
        for(;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock,[&]{return !loads.empty();});
            std::erase_if(loads,[](auto& load) {
                auto* task=reinterpret_cast<ClipTask*>(il2cpp_functions::gchandle_get_target(load->handle));
                if(generation==load->epoch && task && !task->get_IsCompleted())return false;
                load->lease.reset();return true;
            });
            if(!loads.empty())changed.wait_for(lock,std::chrono::milliseconds(25));
        }
    }).detach();}
    void add(std::shared_ptr<LoadingAudio> load){std::lock_guard lock(mutex);loads.push_back(std::move(load));changed.notify_one();}
};
ClipTask* trackAudioLoad(ClipTask* task,std::shared_ptr<void> lease) {
    if(!task)return task;
    auto load=std::make_shared<LoadingAudio>();load->lease=std::move(lease);load->epoch=generation.load();
    load->handle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(task),false);
    static auto* monitor=new AudioLoadMonitor();monitor->add(std::move(load));
    return task;
}
qmc::fs::path localPath(StringW path) {
    std::string value = static_cast<std::string>(path);
    if (value.starts_with("file://")) value.erase(0, 7);
    return value;
}
std::optional<float> opusDuration(const qmc::fs::path& directory) {
    struct Entry {
        qmc::fs::file_time_type infoStamp, directoryStamp, audioStamp;
        std::uintmax_t infoSize{}, audioSize{};
        qmc::fs::path audio;
        std::optional<float> duration;
    };
    static std::mutex mutex;
    static std::unordered_map<qmc::fs::path, Entry> cache;
    try {
        auto info = directory / "Info.dat";
        if (!qmc::fs::exists(info)) info = directory / "info.dat";
        Entry current;
        current.infoStamp = qmc::fs::last_write_time(info);
        current.infoSize = qmc::fs::file_size(info);
        current.directoryStamp = qmc::fs::last_write_time(directory);
        std::optional<Entry> previous;
        { std::lock_guard lock(mutex); auto it = cache.find(directory); if (it != cache.end()) previous = it->second; }
        const bool sameInfo = previous && previous->infoStamp == current.infoStamp &&
            previous->infoSize == current.infoSize && previous->directoryStamp == current.directoryStamp;
        current.audio = sameInfo ? previous->audio : qmc::songAudioPath(directory);
        current.audioStamp = qmc::fs::last_write_time(current.audio);
        current.audioSize = qmc::fs::file_size(current.audio);
        if (sameInfo && previous->audioStamp == current.audioStamp && previous->audioSize == current.audioSize)
            return previous->duration;
        if (qmc::isOpus(current.audio)) current.duration = static_cast<float>(qmc::inspectOpus(current.audio).seconds);
        { std::lock_guard lock(mutex); if (cache.size() >= 16384) cache.clear(); cache.insert_or_assign(directory, current); }
        return current.duration;
    } catch (...) {}
    return {};
}
QMC_MAKE_ADDRESS_HOOK(OpusDurationV2, float, const qmc::fs::path& directory, void* saveData) {
    const auto reading = qmc::holdAudioLoad();
    float cached;
    if (tryCachedDuration && tryCachedDuration(directory.c_str(), &cached)) return cached;
    if (auto duration = opusDuration(directory)) {
        if (storeDuration) storeDuration(directory.c_str(), *duration);
        return *duration;
    }
    return OpusDurationV2(directory, saveData);
}
QMC_MAKE_ADDRESS_HOOK(OpusDurationV4, float, const qmc::fs::path& directory, void* saveData) {
    const auto reading = qmc::holdAudioLoad();
    float cached;
    if (tryCachedDuration && tryCachedDuration(directory.c_str(), &cached)) return cached;
    if (auto duration = opusDuration(directory)) {
        if (storeDuration) storeDuration(directory.c_str(), *duration);
        return *duration;
    }
    return OpusDurationV4(directory, saveData);
}
MAKE_HOOK_MATCH(OpusAudioLoad, &GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync,
                ClipTask*, StringW filePath, bool streamAudio) {
    const auto path = localPath(filePath);
    auto lease = qmc::holdAudioLoad();
    const auto virtualSong = ready ? qmc::virtualmap::readMarker(path) : std::nullopt;
    if (!ready || (!virtualSong && !qmc::isOpus(path))) return trackAudioLoad(OpusAudioLoad(filePath, streamAudio), std::move(lease));
    // Keep continuations asynchronous: completing this task must not re-enter the
    // game's loader halfway through the Unity upload/cleanup operation.
    auto* source = Completion::New_ctor(System::Threading::Tasks::TaskCreationOptions::RunContinuationsAsynchronously);
    auto* task = source->get_Task();
    try {
        auto job=std::make_shared<OpusJob>();job->path=path;job->stream=streamAudio;
        job->epoch=generation.load();job->preview=creatingPreview;
        if(virtualSong)job->requested=std::chrono::steady_clock::now();
        job->handle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(source),false);
        if(!job->handle)throw std::runtime_error("Cannot retain Opus load task");
        if(!virtualSong)opusQueue().push(std::move(job));
        else qmc::quest::requestSong(virtualSong->mapHash,path.parent_path(),job->preview,[job]{return job->cancelled();},
            [job](qmc::SongCache::Bytes song,std::string error) {
                if(job->cancelled()){job->completion()->TrySetCanceled();return;}
                try {
                    if(!song)throw std::runtime_error("Could not download the song: "+error);
                    job->song=std::move(song);opusQueue().push(job);
                }catch(const std::exception& failure){job->completion()->TrySetException(System::Exception::New_ctor(failure.what()));}
            });
    }catch(const std::exception& error){source->TrySetException(System::Exception::New_ctor(error.what()));}
    return trackAudioLoad(task, std::move(lease));
}
MAKE_HOOK_MATCH(OpusPreviewLoad,&GlobalNamespace::FileSystemPreviewMediaData::GetPreviewAudioClip,ClipTask*,GlobalNamespace::FileSystemPreviewMediaData* self) {
    const bool previous=creatingPreview;creatingPreview=true;
    struct Reset{bool value;~Reset(){creatingPreview=value;}} reset{previous};
    // The excerpt is Opus, so it needs this mod's loader.
    std::optional<qmc::quest::PreviewPath> excerpt;
    if(ready)excerpt.emplace(self,true);
    return OpusPreviewLoad(self);
}
}
namespace qmc::quest {
nlohmann::json opusDiagnostics(){return {{"upload_blocks",uploadedBlocks.load()},{"stream_reads",streamReads.load()},{"stream_seeks",streamSeeks.load()},{"stream_loads",streamLoads.load()},{"chunk_loads",chunkLoads.load()},{"pending_loads",pendingLoads.load()},{"pcm_reserved",PcmReservation::allocated()},{"stream_resident_bytes",opusStreamResidentBytes()},{"stream_resident_count",opusStreamResidentCount()},{"stream_pinned_sources",opusStreamPinnedSources()},{"stream_failures",opusStreamFailures()},{"application_active",audioApplicationActive()}};}
void collectOpusClips(){collectClipBudgets();}
#ifdef QMC_DEVICE_VALIDATION
void collectValidationOpusMemory(){collectClipBudgets();}
void* loadValidationPreview(const fs::path& path){
    const bool old=creatingPreview;creatingPreview=true;
    struct Reset{bool value;~Reset(){creatingPreview=value;}} reset{old};
    return GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync(path.string(),true);
}
#endif
bool installOpus() {
    custom_types::Register::AutoRegister();
    ensureAudioLifecycle();
    // Resolve the exported C++ duration functions rather than relying on offsets.
    // Verified exports: SongCore 1.1.26 (1.40.8) and 1.3.5 (1.45.3).
    void* songcore = dlopen("libsongcore.so", RTLD_NOW | RTLD_NOLOAD);
    if (!songcore) { logger.error("SongCore not loaded; Opus conversion disabled"); return false; }
    tryCachedDuration = reinterpret_cast<TryDuration>(dlsym(songcore, "SongCoreFast_TryCachedDuration"));
    storeDuration = reinterpret_cast<StoreDuration>(dlsym(songcore, "SongCoreFast_StoreDuration"));
    logger.info("Shared duration cache {}", tryCachedDuration && storeDuration ? "available" : "not present (standard fallback)");
    const auto v2 = dlsym(songcore, "_ZN8SongCore10SongLoader11LevelLoader17GetLengthForLevelERKNSt6__ndk14__fs10filesystem4pathEPNS_14CustomJSONData25CustomLevelInfoSaveDataV2E");
    const auto v4 = dlsym(songcore, "_ZN8SongCore10SongLoader11LevelLoader17GetLengthForLevelERKNSt6__ndk14__fs10filesystem4pathEPNS_14CustomJSONData28CustomBeatmapLevelSaveDataV4E");
    if (!v2 || !v4) { dlclose(songcore); logger.error("SongCore duration symbols unavailable; Opus conversion disabled"); return false; }
#if QMC_GAME_GENERATION >= 4503
    INSTALL_HOOK(logger, OpusDurationV2, v2);
    INSTALL_HOOK(logger, OpusDurationV4, v4);
    INSTALL_HOOK(logger, OpusAudioLoad);
    INSTALL_HOOK(logger, OpusPreviewLoad);
    ready = hook_OpusDurationV2::OpusDurationV2 && hook_OpusDurationV4::OpusDurationV4 && hook_OpusAudioLoad::OpusAudioLoad;
#else
    INSTALL_HOOK_DIRECT(logger, OpusDurationV2, v2);
    INSTALL_HOOK_DIRECT(logger, OpusDurationV4, v4);
    INSTALL_HOOK(logger, OpusAudioLoad);
    INSTALL_HOOK(logger, OpusPreviewLoad);
    ready = Hook_OpusDurationV2::OpusDurationV2 && Hook_OpusDurationV4::OpusDurationV4 && Hook_OpusAudioLoad::OpusAudioLoad;
#endif
    dlclose(songcore);
    return ready;
}
void cancelOpusLoads() { ++generation; cancelSongDownloads(); qmc::cancelAudioLoads(); }
}
