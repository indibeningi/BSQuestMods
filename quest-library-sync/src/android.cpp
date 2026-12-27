#include "android.hpp"
#include "scotland2/shared/modloader.h"
#include <jni.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace qls::android {
namespace {
jobject activity = nullptr;
std::atomic_bool protectedCpu{false};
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
jobject helperIntent(Env& j) {
    auto type = j.cls("android/content/Intent");
    auto ctor = j.e->GetMethodID(type, "<init>", "()V");
    auto intent = j.e->NewObject(type, ctor); j.check("Cannot create wake helper intent");
    j.e->CallObjectMethod(intent, j.method(intent, "setClassName", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/Intent;"),
        j.str("com.indibeningi.questlibrarysync"), j.str("com.indibeningi.questlibrarysync.WakeService"));
    j.e->CallObjectMethod(intent, j.method(intent, "setAction", "(Ljava/lang/String;)Landroid/content/Intent;"), j.str("LEASE"));
    j.check("Cannot address wake helper"); return intent;
}
bool helperHeld(Env& j) {
    auto resolver = j.e->CallObjectMethod(activity, j.method(activity, "getContentResolver", "()Landroid/content/ContentResolver;")); j.check("Content resolver unavailable");
    auto uriClass = j.cls("android/net/Uri");
    auto parse = j.e->GetStaticMethodID(uriClass, "parse", "(Ljava/lang/String;)Landroid/net/Uri;");
    auto uri = j.e->CallStaticObjectMethod(uriClass, parse, j.str("content://com.indibeningi.questlibrarysync.status/lease")); j.check("Helper URI unavailable");
    j.e->CallVoidMethod(resolver, j.method(resolver, "takePersistableUriPermission", "(Landroid/net/Uri;I)V"), uri, 1);
    j.check("Open Library Sync Helper once to prepare its persistent permission");
    auto cursor = j.e->CallObjectMethod(resolver, j.method(resolver, "query", "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;"), uri, nullptr, nullptr, nullptr, nullptr);
    j.check("Library Sync Helper is not installed or accessible");
    require(cursor != nullptr, "Library Sync Helper did not acknowledge the CPU lease");
    auto present = j.e->CallBooleanMethod(cursor, j.method(cursor, "moveToFirst", "()Z"));
    auto held = present ? j.e->CallIntMethod(cursor, j.method(cursor, "getInt", "(I)I"), 0) : 0;
    j.e->CallVoidMethod(cursor, j.method(cursor, "close", "()V"));
    j.check("Cannot query wake helper"); return held != 0;
}
void helperLease(Env& j) {
    auto component = j.e->CallObjectMethod(activity, j.method(activity, "startForegroundService", "(Landroid/content/Intent;)Landroid/content/ComponentName;"), helperIntent(j));
    j.check("Cannot start Library Sync Helper"); require(component != nullptr, "Install Library Sync Helper to keep the CPU awake");
    for (int i = 0; i < 40; ++i) {
        Env poll; if (helperHeld(poll)) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    throw std::runtime_error("Wake helper did not acquire its CPU lease");
}
// When each host may be asked again, across all threads.
std::mutex paceMutex;
std::map<std::string, std::chrono::steady_clock::time_point> paceNext;
std::string hostOf(const std::string& url) { return url.substr(8, url.find_first_of("/?#", 8) - 8); }
// BeatSaver's API gets at most one new request per interval.
void pace(const std::string& url, std::atomic_bool& cancel) {
    const auto host = hostOf(url);
    std::chrono::steady_clock::time_point turn;
    {
        std::lock_guard guard(paceMutex);
        auto& next = paceNext[host];
        turn = std::max(std::chrono::steady_clock::now(), next);
        if (host == "api.beatsaver.com") next = turn + std::chrono::milliseconds(150);
    }
    while (std::chrono::steady_clock::now() < turn) {
        require(!cancel, "Cancelled");
        std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(turn - std::chrono::steady_clock::now(), std::chrono::milliseconds(50)));
    }
}
// A busy server says how long to wait, and nobody asks it meanwhile.
void backOff(const std::string& url, int seconds) {
    std::lock_guard guard(paceMutex);
    auto& next = paceNext[hostOf(url)];
    next = std::max(next, std::chrono::steady_clock::now() + std::chrono::seconds(std::clamp(seconds, 1, 120)));
}
void download(const std::string& source, Payload& body, uint64_t limit, std::atomic_bool& cancel) {
    Env j; auto* e = j.e; std::string url = source;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
    for (int redirects = 0; redirects <= 5; ++redirects) {
        require(permittedUrl(url), "Unsafe redirect/download URL"); require(!cancel, "Cancelled");
        pace(url, cancel);
        auto urlClass = j.cls("java/net/URL"); auto constructor = e->GetMethodID(urlClass, "<init>", "(Ljava/lang/String;)V"); j.check("URL constructor unavailable");
        auto object = e->NewObject(urlClass, constructor, j.str(url)); j.check("Invalid download URL");
        auto connection = e->CallObjectMethod(object, j.method(object, "openConnection", "()Ljava/net/URLConnection;")); j.check("Cannot open HTTPS connection");
        struct Close {
            JNIEnv* e; jobject connection; jmethodID disconnect; jobject stream{}; jmethodID close{};
            bool reusable = false; // fully read: leave the socket for the next request
            ~Close() {
                if (stream) { e->CallVoidMethod(stream, close); e->ExceptionClear(); }
                if (!reusable) { e->CallVoidMethod(connection, disconnect); e->ExceptionClear(); }
            }
        } cleanup{e, connection, j.method(connection, "disconnect", "()V")};
        e->CallVoidMethod(connection, j.method(connection, "setConnectTimeout", "(I)V"), 15000);
        e->CallVoidMethod(connection, j.method(connection, "setReadTimeout", "(I)V"), 15000);
        e->CallVoidMethod(connection, j.method(connection, "setInstanceFollowRedirects", "(Z)V"), JNI_FALSE);
        auto header = j.method(connection, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
        e->CallVoidMethod(connection, header, j.str("User-Agent"), j.str("QuestLibrarySync/" QLS_VERSION));
        e->CallVoidMethod(connection, header, j.str("Accept-Encoding"), j.str("identity")); j.check("Cannot configure download");
        const auto status = e->CallIntMethod(connection, j.method(connection, "getResponseCode", "()I")); j.check("HTTPS request failed (network/TLS/timeout)");
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            auto location = static_cast<jstring>(e->CallObjectMethod(connection, j.method(connection, "getHeaderField", "(Ljava/lang/String;)Ljava/lang/String;"), j.str("Location"))); j.check("Invalid HTTP redirect");
            // Resolve relative redirects through java.net.URL, then revalidate HTTPS and host syntax.
            auto relativeCtor = e->GetMethodID(urlClass, "<init>", "(Ljava/net/URL;Ljava/lang/String;)V");
            auto next = e->NewObject(urlClass, relativeCtor, object, location); j.check("Invalid redirect location");
            url = j.text(static_cast<jstring>(e->CallObjectMethod(next, j.method(next, "toExternalForm", "()Ljava/lang/String;")))); j.check("Invalid redirect URL");
            continue;
        }
        if (status == 429 || status == 503)
            backOff(url, e->CallIntMethod(connection, j.method(connection, "getHeaderFieldInt", "(Ljava/lang/String;I)I"), j.str("Retry-After"), 5));
        if (status != 200) throw HttpError(status, "HTTP " + std::to_string(status));
        const auto length = e->CallLongMethod(connection, j.method(connection, "getContentLengthLong", "()J")); j.check("Cannot read content length");
        require(length < 0 || static_cast<uint64_t>(length) <= limit, "Download exceeds size limit");
        cleanup.stream = e->CallObjectMethod(connection, j.method(connection, "getInputStream", "()Ljava/io/InputStream;")); j.check("Cannot open download stream");
        cleanup.close = j.method(cleanup.stream, "close", "()V");
        auto read = j.method(cleanup.stream, "read", "([B)I"); auto buffer = e->NewByteArray(65536); j.check("Download buffer allocation failed");
        if (length >= 0) body.expect(static_cast<uint64_t>(length));
        uint64_t total = 0; std::array<char, 65536> bytes;
        while (true) {
            require(!cancel, "Cancelled"); require(std::chrono::steady_clock::now() < deadline, "Download time limit exceeded");
            const auto count = e->CallIntMethod(cleanup.stream, read, buffer); j.check("Download read failed (network/timeout)");
            if (count == -1) break; require(count > 0 && count <= static_cast<int>(bytes.size()), "Invalid download read");
            require(static_cast<uint64_t>(count) <= limit - total, "Download grew beyond limit"); total += count;
            e->GetByteArrayRegion(buffer, 0, count, reinterpret_cast<jbyte*>(bytes.data())); j.check("JNI download buffer failed");
            body.write(bytes.data(), static_cast<size_t>(count));
#ifdef QLS_DEVICE_VALIDATION
            // Diagnostic build only: keep real transfers running long enough to test headset removal and lease renewal.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
#endif
        }
        require(total > 0 && (length < 0 || total == static_cast<uint64_t>(length)), "Incomplete download");
        cleanup.reusable = true;
        return;
    }
    throw std::runtime_error("Too many HTTP redirects");
}
}
void initialize() {
    Env j; auto cls = j.cls("com/unity3d/player/UnityPlayer");
    auto field = j.e->GetStaticFieldID(cls, "currentActivity", "Landroid/app/Activity;"); j.check("Unity activity field unavailable");
    auto local = j.e->GetStaticObjectField(cls, field); j.check("Unity activity unavailable");
    require(local != nullptr, "No Unity activity"); activity = j.e->NewGlobalRef(local); j.check("Cannot retain Unity activity");
}
bool protectionActive() { return protectedCpu.load(); }
bool inBackground() {
    Env j;
    auto type = j.cls("android/app/ActivityManager$RunningAppProcessInfo");
    auto constructor = j.e->GetMethodID(type, "<init>", "()V"); j.check("Process info unavailable");
    auto info = j.e->NewObject(type, constructor); j.check("Cannot create process info");
    auto manager = j.cls("android/app/ActivityManager");
    auto query = j.e->GetStaticMethodID(manager, "getMyMemoryState", "(Landroid/app/ActivityManager$RunningAppProcessInfo;)V");
    j.check("Process state unavailable");
    j.e->CallStaticVoidMethod(manager, query, info); j.check("Cannot read process state");
    const auto field = j.e->GetFieldID(type, "importance", "I"); j.check("Process importance unavailable");
    return j.e->GetIntField(info, field) >= 400; // IMPORTANCE_CACHED
}
struct Awake::Impl {
    jobject lock{};
    bool helper = false;
    std::mutex mutex; std::condition_variable cv; bool stop = false; std::thread renew;
    Impl() {
        Env j; require(activity != nullptr, "Android wake service unavailable");
        auto power = j.e->CallObjectMethod(activity, j.method(activity, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), j.str("power")); j.check("Power service unavailable");
        auto local = j.e->CallObjectMethod(power, j.method(power, "newWakeLock", "(ILjava/lang/String;)Landroid/os/PowerManager$WakeLock;"), 1, j.str("QuestLibrarySync:Update")); j.check("Cannot create wake lock");
        j.e->CallVoidMethod(local, j.method(local, "setReferenceCounted", "(Z)V"), JNI_FALSE);
        j.e->CallVoidMethod(local, j.method(local, "acquire", "(J)V"), static_cast<jlong>(120000));
        if (j.e->ExceptionCheck()) {
            j.e->ExceptionClear(); helper = true;
            try { helperLease(j); } catch (...) { release(j); throw; }
        } else { lock = j.e->NewGlobalRef(local); require(lock != nullptr, "Cannot retain wake lock"); }
        protectedCpu = true;
        try {
            renew = std::thread([this] {
                try {
                    std::unique_lock guard(mutex);
                    while (!cv.wait_for(guard, std::chrono::seconds(45), [this] { return stop; })) {
                        Env thread;
                        if (helper) helperLease(thread);
                        else { thread.e->CallVoidMethod(lock, thread.method(lock, "acquire", "(J)V"), static_cast<jlong>(120000)); thread.check("Cannot renew wake lock"); }
                    }
                } catch (...) { protectedCpu = false; /* Timed lease self-releases. */ }
            });
        } catch (...) { release(j); throw; }
    }
    void release(Env& j) {
        protectedCpu = false;
        if (helper) {
            j.e->CallBooleanMethod(activity, j.method(activity, "stopService", "(Landroid/content/Intent;)Z"), helperIntent(j));
            j.e->ExceptionClear(); helper = false;
        }
        if (!lock) return;
        j.e->CallVoidMethod(lock, j.method(lock, "release", "()V")); j.e->ExceptionClear();
        j.e->DeleteGlobalRef(lock); lock = nullptr;
    }
    ~Impl() {
        { std::lock_guard guard(mutex); stop = true; } cv.notify_all(); if (renew.joinable()) renew.join();
        try { Env j; release(j); } catch (...) {}
    }
};
Awake::Awake() : impl(std::make_unique<Impl>()) {}
Awake::~Awake() = default;
Download downloader() { return download; }
}
