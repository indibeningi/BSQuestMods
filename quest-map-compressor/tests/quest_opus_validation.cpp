#ifndef QMC_DEVICE_VALIDATION
#error Diagnostic driver must never enter a production package
#endif
#include "compressor.hpp"
#include "quest_opus.hpp"
#include "charging.hpp"
#include "library_lock.hpp"
#include "storage.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "paper2_scotland2/shared/logger.hpp"
#if QMC_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
namespace il2cpp_functions=i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#endif
#include "GlobalNamespace/MediaAsyncLoader.hpp"
#include "GlobalNamespace/FileSystemPreviewMediaData.hpp"
#include "GlobalNamespace/AudioClipAsyncLoader.hpp"
#include "System/Threading/Tasks/Task_1.hpp"
#include "System/AggregateException.hpp"
#include "UnityEngine/AudioSource.hpp"
#include "UnityEngine/AudioClip.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Time.hpp"
#include <future>
#include <fstream>
#include <thread>
#include <cmath>
#include <sys/stat.h>

namespace qmc::quest {
namespace {
using Json=nlohmann::json;
using Clock=std::chrono::steady_clock;
using Clip=UnityW<UnityEngine::AudioClip>;
using Task=System::Threading::Tasks::Task_1<Clip>;
using Handle=decltype(il2cpp_functions::gchandle_new(static_cast<Il2CppObject*>(nullptr),false));
constexpr auto logger=Paper::ConstLoggerContext("QMC_OpusValidation");
const fs::path folder="/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressorValidation/opus-0.5.4";
std::atomic_bool started{false};
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
bool regular(const fs::path& path){struct stat s{};return lstat(path.c_str(),&s)==0&&S_ISREG(s.st_mode);}
struct Deadline {
    std::atomic_bool stopped{false};std::thread worker;
    Deadline(std::atomic_bool& cancel,Clock::time_point until):worker([this,&cancel,until]{
        while(!stopped&&Clock::now()<until&&regular(folder/"opus-driver-enable"))
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(!stopped)cancel=true;
    }){}
    ~Deadline(){stopped=true;worker.join();}
};
void mainThread(std::function<void()> action){
    auto done=std::make_shared<std::promise<void>>();auto wait=done->get_future();auto phase=std::make_shared<std::atomic_int>(0);
    BSML::MainThreadScheduler::ScheduleNextFrame([action=std::move(action),done,phase]{int pending=0;if(!phase->compare_exchange_strong(pending,1))return;try{action();done->set_value();}catch(...){done->set_exception(std::current_exception());}});
    if(wait.wait_for(std::chrono::seconds(60))!=std::future_status::ready){int pending=0;if(phase->compare_exchange_strong(pending,2))throw std::runtime_error("No Unity frame within validation deadline");}
    wait.get();

}
struct Root {
    Handle handle{};
    explicit Root(void* object){require(object!=nullptr,"Missing managed validation object");handle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(object),false);require(handle!=0,"Cannot root validation object");}
    ~Root(){if(handle)il2cpp_functions::gchandle_free(handle);}
    template<class T>T* get(){return reinterpret_cast<T*>(il2cpp_functions::gchandle_get_target(handle));}
};
void waitTask(Task* task){
    const auto end=Clock::now()+std::chrono::seconds(60);
    while(!task->get_IsCompleted()){require(Clock::now()<end,"Audio task timed out");std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    if(task->get_IsFaulted())throw std::runtime_error(static_cast<std::string>(task->get_Exception()->ToString()));
}
Json playback(const fs::path& path,bool stream){
    const auto before=opusDiagnostics();const auto began=Clock::now();
    Task* task{};mainThread([&]{task=GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync(path.string(),stream);});Root taskRoot(task);waitTask(task);
    require(!task->get_IsCanceled(),"Playback task unexpectedly cancelled");
    Clip clip=task->get_Result();require(bool(clip),"Missing audio clip");Root clipRoot(clip.ptr());
    Json result={{"stream_requested",stream},{"load_ms",std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-began).count()}};
    UnityEngine::GameObject* host{};UnityEngine::AudioSource* source{};
    try {
        mainThread([&]{
            result["samples"]=clip->get_samples();result["channels"]=clip->get_channels();result["frequency"]=clip->get_frequency();
            host=UnityEngine::GameObject::New_ctor("QMC isolated playback validation");UnityEngine::Object::DontDestroyOnLoad(host);
            source=host->AddComponent<UnityEngine::AudioSource*>();source->set_playOnAwake(false);source->set_loop(false);source->set_spatialBlend(0);source->set_volume(.05f);source->set_clip(clip);source->Play();
        });Root hostRoot(host);
        if(!stream){
            auto expected=decodeOpus(path,opusPcmLimit);
            mainThread([&]{ArrayW<float> data(4096);require(clip->GetData(data,0),"GetData failed");double error=0;for(std::size_t i=0;i<data.size();++i)error=std::max(error,std::abs(double(data[i])-expected[i]));result["pcm_max_error"]=error;require(error<1e-6,"Unity PCM differs from native decode");});
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        mainThread([&]{
            result["playing"]=source->get_isPlaying();result["time_before_seek"]=source->get_time();
            ArrayW<float> output(2048);source->GetOutputData(output,0);double energy=0;for(float v:output){require(std::isfinite(v),"Nonfinite audio output");energy+=v*v;}
            result["output_rms"]=std::sqrt(energy/output.size());require(energy>1e-10,"Audio output remained silent");require(source->get_isPlaying()&&source->get_time()>.3f,"Audio did not advance");
            source->set_time(std::min(2.f,clip->get_length()*.4f));
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        mainThread([&]{result["time_after_seek"]=source->get_time();require(source->get_isPlaying()&&source->get_time()>2.3f,"Playback did not advance after seek");source->Stop();source->set_clip(nullptr);UnityEngine::Object::Destroy(host);host=nullptr;UnityEngine::Object::Destroy(clip);});
    }catch(...){mainThread([&]{if(host)UnityEngine::Object::Destroy(host);if(clip)UnityEngine::Object::Destroy(clip);});throw;}
    result["before"]=before;result["after"]=opusDiagnostics();result["passed"]=true;return result;
}
Json cachedPreview(const fs::path& path){
    GlobalNamespace::FileSystemPreviewMediaData* preview{};GlobalNamespace::FileSystemPreviewMediaData* other{};
    Task* first{};Task* second{};Task* middle{};Task* third{};
    const auto copy=path.parent_path()/"cache-second.egg";
    fs::copy_file(path,copy,fs::copy_options::overwrite_existing);
    mainThread([&]{
        auto* loader=GlobalNamespace::AudioClipAsyncLoader::CreateDefault();
        preview=GlobalNamespace::FileSystemPreviewMediaData::New_ctor(nullptr,
            loader,path.parent_path().string(),"unused.png",path.filename().string());
        other=GlobalNamespace::FileSystemPreviewMediaData::New_ctor(nullptr,
            loader,path.parent_path().string(),"unused.png",copy.filename().string());
        first=preview->GetPreviewAudioClip();
        second=preview->GetPreviewAudioClip();
        middle=other->GetPreviewAudioClip();
        third=preview->GetPreviewAudioClip();
    });
    Root previewRoot(preview),otherRoot(other),firstRoot(first),secondRoot(second),middleRoot(middle),thirdRoot(third);
    require(first==second&&first==third,"Preview loader did not reuse its in-flight task");
    waitTask(first);waitTask(middle);
    require(!first->get_IsCanceled()&&!middle->get_IsCanceled(),"Changing or repeating a preview cancelled a shared cached task");
    mainThread([&]{require(bool(first->get_Result())&&bool(middle->get_Result()),"Repeated preview returned no live audio");for(int i=0;i<3;++i)preview->UnloadPreviewAudioClip();other->UnloadPreviewAudioClip();});
    return {{"passed",true},{"reused_task",true},{"retained_a_b_a",true},{"cancelled",false}};
}
Json destroyedStreams(const fs::path& path){
    const auto baseline=opusDiagnostics();std::vector<std::shared_ptr<Root>> wrappers;Json rounds=Json::array();
    for(int i=0;i<5;++i){
        Task* task{};mainThread([&]{task=GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync(path.string(),true);});
        Root taskRoot(task);waitTask(task);require(!task->get_IsCanceled(),"Streaming pressure task was cancelled");
        auto clip=task->get_Result();require(bool(clip),"Streaming pressure returned no clip");
        // Keep every managed wrapper rooted even after Destroy, reproducing the
        // case where delegate GC cannot reclaim resident streaming buffers.
        wrappers.push_back(std::make_shared<Root>(clip.ptr()));
        const auto loaded=opusDiagnostics();mainThread([clip]{UnityEngine::Object::Destroy(clip);});
        mainThread([&]{require(!clip,"Native clip destruction did not finish");collectValidationOpusMemory();});
        const auto released=opusDiagnostics();
        require(released.at("pcm_reserved").get<std::size_t>()<=baseline.at("pcm_reserved").get<std::size_t>(),"Destroyed streaming clip retained its PCM reservation");
        rounds.push_back({{"loaded",loaded},{"released",released}});
    }
    return {{"passed",true},{"retained_wrappers",wrappers.size()},{"rounds",rounds}};
}
Json previews(const fs::path& path){
    std::vector<std::shared_ptr<Root>> roots;Task* normal{};
    mainThread([&]{for(int i=0;i<8;++i)roots.push_back(std::make_shared<Root>(loadValidationPreview(path)));normal=GlobalNamespace::MediaAsyncLoader::LoadAudioClipAsync(path.string(),false);roots.push_back(std::make_shared<Root>(normal));});
    int completed=0;const auto deadline=Clock::now()+std::chrono::seconds(60);
    while(!roots.empty()){
        require(Clock::now()<deadline,"Queued preview tasks did not finish");
        for(auto it=roots.begin();it!=roots.end();){auto* task=(*it)->get<Task>();if(!task->get_IsCompleted()){++it;continue;}
            waitTask(task);require(!task->get_IsCanceled(),"Selection cancelled an externally held preview task");
            ++completed;auto clip=task->get_Result();mainThread([clip]{if(clip)UnityEngine::Object::Destroy(clip);});it=roots.erase(it);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(completed==9,"Missing completed preview or gameplay load");
    return {{"passed",true},{"cancelled_previews",0},{"completed",completed},{"normal_load_cancelled",false}};
}
void timer(){
    auto* attached=il2cpp_functions::thread_attach(il2cpp_functions::domain_get());
    std::string last;const auto end=Clock::now()+std::chrono::minutes(30);
    while(regular(folder/"opus-driver-enable")&&Clock::now()<end){
        try {
            if(regular(folder/"opus-driver-request.json")){
                std::ifstream input(folder/"opus-driver-request.json");auto request=Json::parse(input);const auto seq=request.at("seq").dump();
                if(seq!=last){last=seq;Json report={{"seq",request["seq"]},{"passed",false},{"phase","starting"}};storage::writeJson(folder/"opus-driver-result.json",report);
                    try {
                        const auto command=request.at("command").get<std::string>();
                        if(command=="destroyed-streams"){
                            const auto file=folder/"sample.egg";require(regular(file)&&isOpus(file),"Missing isolated Opus fixture");
                            report["destroyed_streams"]=destroyedStreams(file);
                        }else if(command=="cached-preview"){
                            const auto file=folder/"sample.egg";require(regular(file)&&isOpus(file),"Missing isolated Opus fixture");
                            report["cached_preview"]=cachedPreview(file);
                        }else if(command=="playback"){
                            const auto file=folder/"sample.egg";require(regular(file)&&isOpus(file),"Missing isolated Opus fixture");
                            report["normal"]=playback(file,false);report["phase"]="normal-passed";storage::writeJson(folder/"opus-driver-result.json",report);
                            report["stream"]=playback(file,true);report["phase"]="stream-passed";storage::writeJson(folder/"opus-driver-result.json",report);
                            report["cached_preview"]=cachedPreview(file);
                            report["previews"]=previews(file);
                        }else if(command=="library-lock"){
                            auto lease=tryLibraryMutation(libraryMutationLockPath);
                            require(bool(lease),"Library lock occupied by another operation");
                            require(!tryLibraryMutation(libraryMutationLockPath),"Android allowed two independent owners of the library lock");
                            lease.reset();
                            lease=tryLibraryMutation(libraryMutationLockPath);
                            require(bool(lease),"Android library lock survived descriptor close");
                            report["lock_path"]=libraryMutationLockPath;
                            report["independent_handle_exclusion"]=true;report["release_verified"]=true;
                        }else if(command=="charging"){
                            configureBackgroundThread();
                            const auto libraryLease=tryLibraryMutation(libraryMutationLockPath);
                            require(bool(libraryLease),"Library occupied before charging validation");
                            std::atomic_bool cancel{false};android::Awake protection;
                            const auto duration=std::clamp(request.value("seconds",180),10,600);
                            const auto until=Clock::now()+std::chrono::seconds(duration);unsigned rounds=0;
                            Deadline deadline(cancel,until);
                            while(Clock::now()<until&&regular(folder/"opus-driver-enable")){
                                auto result=run(folder/"charging-maps",Options{.apply=true},cancel);
                                if(cancel)break;
                                require(result.value("errors",1u)==0&&result.value("converted_audio",0u)==1,"Charging fixture failed to encode exactly one audio");
                                report["rounds"]=++rounds;report["last_pass"]=result;report["phase"]="compressing";storage::writeJson(folder/"opus-driver-result.json",report);
                                // Only the explicitly isolated fixture is reset for sustained work.
                                const auto original=folder/"original.egg",audio=folder/"charging-maps/map/song.egg";
                                fs::copy_file(original,audio,fs::copy_options::overwrite_existing);
                                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                            }
                            require(rounds>0,"Charging validation made no compression progress");
                        }else if(command=="snapshot")report["opus"]=opusDiagnostics();
                        else throw std::runtime_error("Unknown isolated validation command");
                        report["phase"]="complete";report["passed"]=true;
                    }catch(const std::exception& e){report["error"]=e.what();logger.error("Validation failed: {}",e.what());}
                    catch(...){report["error"]="Unknown managed validation error";}
                    storage::writeJson(folder/"opus-driver-result.json",report);
                }
            }
        }catch(const std::exception& e){logger.error("Validation request: {}",e.what());}
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    if(attached)il2cpp_functions::thread_detach(attached);
}
}
bool beginOpusValidationIfRequested(){
    if(!regular(folder/"opus-driver-enable"))return false;
    if(!started.exchange(true))std::thread(timer).detach();return true;
}
}
