#include "restore.hpp"
#include "work_error.hpp"
#if QMC_GAME_GENERATION >= 4503
#include "beatsaber-hook/shared/api.hpp"
namespace il2cpp_functions = i2c::functions;
#else
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#endif
#include "System/Net/WebRequest.hpp"
#include "System/Net/WebException.hpp"
#include "System/AggregateException.hpp"
#include "System/Net/HttpWebRequest.hpp"
#include "System/Net/WebHeaderCollection.hpp"
#include "System/Net/HttpWebResponse.hpp"
#include "System/Net/ServicePoint.hpp"
#include "System/Net/ServicePointScheduler.hpp"
#include "System/Net/HttpStatusCode.hpp"
#include "System/IO/Stream.hpp"
#include "System/Threading/Tasks/Task_1.hpp"
#include <chrono>
#include <stdexcept>
#include <thread>

namespace qmc::quest {
namespace {
template<class T> Il2CppClass* managedClass() {
#if QMC_GAME_GENERATION >= 4503
    return i2c::class_of<T>();
#else
    return classof(T);
#endif
}
using ManagedHandle = decltype(il2cpp_functions::gchandle_new(static_cast<Il2CppObject*>(nullptr), false));
void require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
// All .NET work runs on a worker attached to IL2CPP. No networking or filesystem
// operations are scheduled onto Unity's main thread.
struct AttachedThread {
    Il2CppThread* thread{};
    AttachedThread(){if(!il2cpp_functions::thread_current())thread=il2cpp_functions::thread_attach(il2cpp_functions::domain_get());}
    ~AttachedThread(){if(thread)il2cpp_functions::thread_detach(thread);}
};
struct Root {
    ManagedHandle handle{};
    explicit Root(void* object,bool pinned=false){require(object!=nullptr,"Missing managed download object");handle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(object),pinned);}
    ~Root(){if(handle)il2cpp_functions::gchandle_free(handle);}
};
struct NotFound : std::runtime_error {NotFound():std::runtime_error("Original server rejected request: HTTP 404"){}};
template<typename T> T await(System::Threading::Tasks::Task_1<T>* task,
                             System::Net::HttpWebRequest* request,
                             std::atomic_bool& cancel) {
    Root root(task);const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
    while(!task->get_IsCompleted()) {
        if(cancel){request->Abort();throw std::runtime_error("Original download cancelled");}
        if(std::chrono::steady_clock::now()>=deadline){request->Abort();throw RetryableError(WorkFailure::network,"Original download timed out");}
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    require(!cancel,"Original download cancelled");
    if(task->get_IsFaulted()) {
        auto* error=task->get_Exception();auto* inner=error?error->get_InnerException():nullptr;
        if(inner && il2cpp_functions::class_is_assignable_from(managedClass<System::Net::WebException*>(),reinterpret_cast<Il2CppObject*>(inner)->klass)) {
            auto* response=static_cast<System::Net::WebException*>(inner)->get_Response();
            if(response && il2cpp_functions::class_is_assignable_from(managedClass<System::Net::HttpWebResponse*>(),reinterpret_cast<Il2CppObject*>(response)->klass)) {
                const int status=static_cast<int>(static_cast<System::Net::HttpWebResponse*>(response)->get_StatusCode());
                response->Close();
                if(status==404)throw NotFound();
                if(status>=400&&status<500&&status!=408&&status!=429)
                    throw std::runtime_error("Original server rejected request: HTTP "+std::to_string(status));
            }
        }
        throw RetryableError(WorkFailure::network,"Original download network failure");
    }
    if(task->get_IsCanceled())throw RetryableError(WorkFailure::network,"Original server interrupted download");
    return task->get_Result();
}
bool permitted(const std::string& url) {
    return (url.starts_with("https://api.beatsaver.com/maps/hash/")||
            url.starts_with("https://cdn.beatsaver.com/")||url.starts_with("https://r2cdn.beatsaver.com/")||
            url.starts_with("https://cfcdn.beatsaver.com/")||url.starts_with("https://eu.cdn.beatsaver.com/")||
            url.starts_with("https://na.cdn.beatsaver.com/"))&&
           url.find_first_of("\r\n\\@ ",8)==std::string::npos;
}
// .NET opens two connections per server unless told otherwise, and every map
// comes from the same one. Going slower is the only cost of this not working.
void allowParallelDownloads(System::Net::HttpWebRequest* request) {
    constexpr int connections=8;
    try {
        auto* point=request->get_ServicePoint();if(!point)return;
        if(point->__cordl_internal_get_connectionLimit()<connections)point->__cordl_internal_set_connectionLimit(connections);
        auto* scheduler=point->get_Scheduler();
        if(scheduler&&scheduler->__cordl_internal_get_connectionLimit()<connections)scheduler->__cordl_internal_set_connectionLimit(connections);
    } catch(...) {}
}
// Streams one HTTPS response. `background` work yields to loading and gameplay;
// a song the player is waiting for must not, or it would wait for itself.
// Returns false for HTTP 404.
bool transfer(const std::string& url,std::uintmax_t maximum,std::atomic_bool& cancel,bool background,
              const std::function<void(const std::uint8_t*,std::size_t)>& consume) {
    auto checkpoint=[&]{if(background)backgroundCheckpoint(cancel);else require(!cancel,"Original download cancelled");};
    try {
    require(permitted(url),"Unsupported original download URL");checkpoint();AttachedThread attached;
    auto* request=static_cast<System::Net::HttpWebRequest*>(System::Net::WebRequest::Create(url));Root requestRoot(request);
    // Keep Unity/Mono's normal certificate and hostname verification. Following
    // redirects could leave the allowlisted HTTPS hosts, so reject them.
    allowParallelDownloads(request);
    request->set_AllowAutoRedirect(false);request->set_Timeout(30000);
    request->get_Headers()->SetInternal("User-Agent","QuestMapCompressor/" QMC_MOD_VERSION);
    struct Cleanup {
        System::Net::HttpWebRequest* request;System::Net::WebResponse* response{};System::IO::Stream* stream{};
        ManagedHandle responseHandle{},streamHandle{};
        ~Cleanup(){try{if(stream)stream->Close();}catch(...){}try{if(response)response->Close();}catch(...){}try{request->Abort();}catch(...){}if(streamHandle)il2cpp_functions::gchandle_free(streamHandle);if(responseHandle)il2cpp_functions::gchandle_free(responseHandle);}
    } cleanup{request};
    System::Net::HttpWebResponse* response{};
    try{response=static_cast<System::Net::HttpWebResponse*>(await(request->GetResponseAsync(),request,cancel));}
    catch(const NotFound&){return false;}
    require(response!=nullptr,"Missing original download response");cleanup.response=response;cleanup.responseHandle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(response),false);
    const auto status=static_cast<int>(response->get_StatusCode());
    if(status==408||status==429||status>=500)throw RetryableError(WorkFailure::network,"Original server temporarily unavailable");
    require(status==200,"Original server returned an HTTP error");
    auto* stream=response->GetResponseStream();require(stream!=nullptr,"Missing original download stream");cleanup.stream=stream;cleanup.streamHandle=il2cpp_functions::gchandle_new(reinterpret_cast<Il2CppObject*>(stream),false);
    ArrayW<std::uint8_t> buffer(static_cast<il2cpp_array_size_t>(65536));Root bufferRoot(buffer.convert(),true);
    std::uintmax_t total=0;
    auto deadline=std::chrono::steady_clock::now()+std::chrono::minutes(10);
    while(true) {
        const auto pauseStart=std::chrono::steady_clock::now();checkpoint();deadline+=std::chrono::steady_clock::now()-pauseStart;
        if(std::chrono::steady_clock::now()>=deadline)throw RetryableError(WorkFailure::network,"Original download exceeded time limit");
        const auto count=await(stream->ReadAsync(buffer,0,static_cast<int>(buffer.size())),request,cancel);
        require(count>=0&&static_cast<std::size_t>(count)<=buffer.size(),"Invalid original download read");if(!count)break;
        if(static_cast<std::uintmax_t>(count)>maximum-total)throw TooLarge("Download is larger than allowed");total+=count;
        consume(reinterpret_cast<const std::uint8_t*>(buffer.begin()),static_cast<std::size_t>(count));
    }
    if(!total)throw RetryableError(WorkFailure::network,"Empty original download");
    return true;
    }catch(const std::exception&){throw;}
    catch(...){throw RetryableError(WorkFailure::network,"Managed network operation failed");}
}
std::vector<std::uint8_t> fetch(const std::string& url,std::size_t maximum,std::atomic_bool& cancel,bool background) {
    std::vector<std::uint8_t> result;
    transfer(url,maximum,cancel,background,[&](const std::uint8_t* data,std::size_t count){result.insert(result.end(),data,data+count);});
    return result;
}
}
virtualmap::Fetch memoryDownload(bool background){
    return [background](const std::string& url,std::size_t maximum,std::atomic_bool& cancel){return fetch(url,maximum,cancel,background);};
}
}
