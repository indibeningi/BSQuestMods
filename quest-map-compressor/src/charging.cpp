#include "charging.hpp"
#include "compressor.hpp"
#include "storage.hpp"
#include "scotland2/shared/modloader.h"
#include <jni.h>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>

namespace qmc::android {
namespace {
jobject activity = nullptr;
std::atomic_bool protectedCpu{false},suppressed{false};
struct Env {
    JNIEnv* e{}; bool attached = false;
    Env() {
        if (!modloader_jvm) throw std::runtime_error("Android JVM unavailable");
        if (modloader_jvm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK) {
            if (modloader_jvm->AttachCurrentThread(&e, nullptr) != JNI_OK) throw std::runtime_error("Cannot attach Android worker");
            attached = true;
        }
        if (e->PushLocalFrame(128) != 0) { e->ExceptionClear(); if (attached) modloader_jvm->DetachCurrentThread(); throw std::runtime_error("JNI local frame allocation failed"); }
    }
    ~Env() { e->ExceptionClear(); e->PopLocalFrame(nullptr); if (attached) modloader_jvm->DetachCurrentThread(); }
    void check(const char* operation) {
        if (e->ExceptionCheck()) {
            auto exception = e->ExceptionOccurred(); e->ExceptionClear();
            std::string detail;
            auto type = e->GetObjectClass(exception);
            auto method = e->GetMethodID(type, "toString", "()Ljava/lang/String;");
            auto message = static_cast<jstring>(e->CallObjectMethod(exception, method));
            if (!e->ExceptionCheck() && message) {
                auto bytes = e->GetStringUTFChars(message, nullptr);
                if (bytes) { detail = bytes; e->ReleaseStringUTFChars(message, bytes); }
            }
            e->ExceptionClear(); throw std::runtime_error(std::string(operation) + ": " + detail);
        }
    }
    jclass cls(const char* name) { auto c = e->FindClass(name); check("Android class unavailable"); if (!c) throw std::runtime_error("Android class missing"); return c; }
    jmethodID method(jobject o, const char* name, const char* sig) {
        if (!o) throw std::runtime_error("Android object unavailable");
        auto c = e->GetObjectClass(o); auto id = e->GetMethodID(c, name, sig); e->DeleteLocalRef(c);
        check("Android method unavailable"); if (!id) throw std::runtime_error("Android method missing"); return id;
    }
    jstring str(const std::string& text) { auto s = e->NewStringUTF(text.c_str()); check("JNI string allocation failed"); return s; }
    std::string text(jstring s) {
        if (!s) return ""; const char* chars = e->GetStringUTFChars(s, nullptr); check("JNI string access failed");
        std::string value(chars); e->ReleaseStringUTFChars(s, chars); return value;
    }
};
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
jobject helperIntent(Env& j,const std::string& token) {
    auto type = j.cls("android/content/Intent");
    auto ctor = j.e->GetMethodID(type, "<init>", "()V");
    auto intent = j.e->NewObject(type, ctor); j.check("Cannot create wake helper intent");
    j.e->CallObjectMethod(intent, j.method(intent, "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
        j.str("com.indibeningi.questmapcompressor"), j.str("com.indibeningi.questmapcompressor.WakeService"));
    j.e->CallObjectMethod(intent, j.method(intent, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;"), j.str("LEASE"));
    j.e->CallObjectMethod(intent,j.method(intent,"putExtra","(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),j.str("token"),j.str(token));
    j.check("Cannot address wake helper"); return intent;
}
// `renew` also asks a running service to extend its lease (helper 0.5.5; older
// ones ignore it). Unlike startForegroundService, a query is never refused.
bool helperHeld(Env& j,const std::string& token,bool renew=false) {
    auto resolver = j.e->CallObjectMethod(activity, j.method(activity, "getContentResolver", "()Landroid/content/ContentResolver;")); j.check("Content resolver unavailable");
    auto uriClass = j.cls("android/net/Uri");
    auto parse = j.e->GetStaticMethodID(uriClass, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    auto uri = j.e->CallStaticObjectMethod(uriClass, parse, j.str("content://com.indibeningi.questmapcompressor.status/lease")); j.check("Helper URI unavailable");
    j.e->CallVoidMethod(resolver, j.method(resolver, "takePersistableUriPermission", "(Landroid/net/Uri;I)V"), uri, 1);
    j.check("Open Map Compressor Helper once to prepare its persistent permission");
    jstring selection=nullptr;jobjectArray arguments=nullptr;
    if(renew) {
        selection=j.str("renew");
        arguments=j.e->NewObjectArray(1,j.cls("java/lang/String"),j.str(token));j.check("Cannot build the renewal request");
    }
    auto cursor = j.e->CallObjectMethod(resolver, j.method(resolver, "query", "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;"), uri, nullptr, selection, arguments, nullptr);
    j.check("Map Compressor Helper is not installed or accessible");
    require(cursor != nullptr, "Map Compressor Helper did not acknowledge the CPU lease");
    auto present = j.e->CallBooleanMethod(cursor, j.method(cursor, "moveToFirst", "()Z"));
    auto held = present ? j.e->CallIntMethod(cursor, j.method(cursor, "getInt", "(I)I"), 0) : 0;
    const auto getString=j.method(cursor,"getString","(I)Ljava/lang/String;");
    auto owner=present?j.text(static_cast<jstring>(j.e->CallObjectMethod(cursor,getString,2))):std::string();
    auto blocked=present?j.text(static_cast<jstring>(j.e->CallObjectMethod(cursor,getString,3))):std::string();
    if(blocked==token)suppressed=true;
    if(owner!=token)held=0;
    j.e->CallVoidMethod(cursor, j.method(cursor, "close", "()V"));
    j.check("Cannot query wake helper"); return held != 0;
}
void helperLease(Env& j,const std::string& token) {
    auto component = j.e->CallObjectMethod(activity, j.method(activity, "startForegroundService", "(Landroid/content/Intent;)Landroid/content/ComponentName;"), helperIntent(j,token));
    j.check("Cannot start Map Compressor Helper"); require(component != nullptr, "Install Map Compressor Helper to keep the CPU awake");
    for (int i = 0; i < 40; ++i) {
        Env poll; if (helperHeld(poll,token)) return;
        require(!suppressed,"CPU protection paused by user");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    throw std::runtime_error("Wake helper did not acquire its CPU lease");
}

}
void initialize() {
    Env j; auto cls = j.cls("com/unity3d/player/UnityPlayer");
    auto field = j.e->GetStaticFieldID(cls, "currentActivity", "Landroid/app/Activity;"); j.check("Unity activity field unavailable");
    auto local = j.e->GetStaticObjectField(cls, field); j.check("Unity activity unavailable");
    require(local != nullptr, "No Unity activity"); activity = j.e->NewGlobalRef(local); j.check("Cannot retain Unity activity");
    // Takes the helper's grant now: one that was never taken is lost as soon as
    // the game is stopped, long before the first lease succeeds.
    try { helperHeld(j, ""); } catch (const std::exception&) {}  // no helper, or never opened
}
bool protectionActive() { return protectedCpu.load(); }
struct Awake::Impl {
    std::mutex mutex; std::condition_variable cv; bool stop=false,helper=false;
    const bool keepAwake;
    std::thread monitor;
    const std::string token=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    std::chrono::steady_clock::time_point renewAt{};
    void release(Env& j) {
        protectedCpu=false;
        if(helper) {
            j.e->CallBooleanMethod(activity,j.method(activity,"stopService","(Landroid/content/Intent;)Z"),helperIntent(j,token));
            j.e->ExceptionClear();helper=false;
        }
    }
    void sample() {
        bool powered=false,interactive=true,background=false,powerStateKnown=false;int thermal=0,temperature=0;std::string error;
        try {
            Env j;require(activity!=nullptr,"Android power bridge unavailable");
            auto power=j.e->CallObjectMethod(activity,j.method(activity,"getSystemService","(Ljava/lang/String;)Ljava/lang/Object;"),j.str("power"));j.check("Power service unavailable");
            interactive=j.e->CallBooleanMethod(power,j.method(power,"isInteractive","()Z"));j.check("Cannot read display state");
            auto filterClass=j.cls("android/content/IntentFilter");
            auto filter=j.e->NewObject(filterClass,j.e->GetMethodID(filterClass,"<init>","(Ljava/lang/String;)V"),j.str("android.intent.action.BATTERY_CHANGED"));j.check("Battery filter unavailable");
            auto battery=j.e->CallObjectMethod(activity,j.method(activity,"registerReceiver","(Landroid/content/BroadcastReceiver;Landroid/content/IntentFilter;)Landroid/content/Intent;"),nullptr,filter);j.check("Battery state unavailable");
            require(battery!=nullptr,"Battery state missing");
            auto extra=j.method(battery,"getIntExtra","(Ljava/lang/String;I)I");
            powered=j.e->CallIntMethod(battery,extra,j.str("plugged"),0)!=0;
            temperature=j.e->CallIntMethod(battery,extra,j.str("temperature"),0);j.check("Cannot read charging state");
            auto powerClass=j.e->GetObjectClass(power);auto thermalMethod=j.e->GetMethodID(powerClass,"getCurrentThermalStatus","()I");
            if(j.e->ExceptionCheck())j.e->ExceptionClear();
            else if(thermalMethod){thermal=j.e->CallIntMethod(power,thermalMethod);j.check("Cannot read thermal status");}
            // Android kills a cached process that keeps using the CPU (importance 400 and up:
            // the user left the game). A game asleep on top stays at 325.
            auto processClass=j.cls("android/app/ActivityManager$RunningAppProcessInfo");
            auto process=j.e->NewObject(processClass,j.e->GetMethodID(processClass,"<init>","()V"));j.check("Process state unavailable");
            auto managerClass=j.cls("android/app/ActivityManager");
            j.e->CallStaticVoidMethod(managerClass,j.e->GetStaticMethodID(managerClass,"getMyMemoryState","(Landroid/app/ActivityManager$RunningAppProcessInfo;)V"),process);
            j.check("Cannot read the process state");
            background=j.e->GetIntField(process,j.e->GetFieldID(processClass,"importance","I"))>=400;j.check("Cannot read the process state");
            powerStateKnown=true;
            const bool permitted=keepAwake&&powered&&!background&&thermal<3&&temperature<450&&!suppressed;
            if(permitted) {
                if(std::chrono::steady_clock::now()>=renewAt || !protectedCpu) {
                    helper=true;
                    try{helperLease(j,token);protectedCpu=true;}
                    catch(const std::exception&){
                        // Android may refuse the start once the game is in the
                        // background; a running lease can still be extended.
                        if(!protectedCpu || !helperHeld(j,token,true))throw;
                    }
                    renewAt=std::chrono::steady_clock::now()+std::chrono::seconds(40);
                } else protectedCpu=helperHeld(j,token);
            } else release(j);
        }catch(const std::exception& e){
            error=e.what();protectedCpu=false;
            // A successful start without an acknowledgement must not keep
            // renewing an idle wake lock (for example, missing URI permission).
            try{Env cleanup;release(cleanup);}catch(...){}
        }
        const bool pause=powerStateKnown?background||thermal>=3||temperature>=450||(!interactive&&(!powered||!protectedCpu)):keepAwake;
        qmc::setBackgroundPowerPaused(pause);
        try {
            const fs::path folder="/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressor";
            fs::create_directories(folder);
            storage::writeJson(folder/"charging-status.json",{{"active",true},{"powered",powered},{"interactive",interactive},
                {"wake_lock",protectedCpu.load()},{"background",background},{"thermal_status",thermal},{"battery_temperature_deci_c",temperature},
                {"paused",pause},{"power_state_known",powerStateKnown},{"user_suppressed",suppressed.load()},{"error",error},{"unix_ms",std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()}});
        }catch(...){}
    }
    explicit Impl(bool wake):keepAwake(wake) {
        suppressed=false;sample();
        try{monitor=std::thread([this] {
            std::unique_lock lock(mutex);
            while(!cv.wait_for(lock,std::chrono::seconds(5),[this]{return stop;})) {lock.unlock();sample();lock.lock();}
        });}catch(...){try{Env cleanup;release(cleanup);}catch(...){}qmc::setBackgroundPowerPaused(false);throw;}
    }
    ~Impl() {
        {std::lock_guard lock(mutex);stop=true;}cv.notify_all();if(monitor.joinable())monitor.join();
        try{Env j;release(j);}catch(...){}
        qmc::setBackgroundPowerPaused(false);
        try{storage::writeJson("/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressor/charging-status.json",{{"active",false},{"wake_lock",false},{"paused",false}});}catch(...){}
    }
};
Awake::Awake(bool keepAwake):impl(std::make_unique<Impl>(keepAwake)) {}
Awake::~Awake()=default;
}
