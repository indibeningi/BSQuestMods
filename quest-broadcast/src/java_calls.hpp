#pragma once
// Calls into Android classes from any thread.
#include "utf.hpp"
#include <cstdarg>
#include <cstdint>
#include <jni.h>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>

namespace broadcast::java {

JNIEnv* environment(); // Of the current thread. Attaches it to the virtual machine if needed.

// Consecutive Java calls: after the first exception, the rest do nothing.
class Calls {
    JNIEnv* env_ = environment();
    bool failed_ = env_ == nullptr;
    std::string error_ = failed_ ? "Java is not available" : "";

    bool caught() {
        const auto thrown = env_->ExceptionOccurred();
        if (!thrown) return failed_;
        env_->ExceptionClear();
        if (!failed_) {
            failed_ = true;
            const auto describe = env_->GetMethodID(env_->FindClass("java/lang/Throwable"), "toString", "()Ljava/lang/String;");
            error_ = text(static_cast<jstring>(env_->CallObjectMethod(thrown, describe)));
            env_->ExceptionClear();
        }
        return true;
    }

public:
    Calls() { if (env_ && env_->PushLocalFrame(64) != 0) failed_ = true; }
    ~Calls() { if (env_) env_->PopLocalFrame(nullptr); }
    JNIEnv* operator->() { return env_; }
    bool ok() const { return !failed_; }
    const std::string& error() const { return error_; }

    // The JNI "UTF" functions use a variant that does not work for emojis: go through UTF-16.
    std::string text(jstring value) {
        if (!value) return {};
        std::u16string wide(static_cast<std::size_t>(env_->GetStringLength(value)), u'\0');
        env_->GetStringRegion(value, 0, static_cast<jsize>(wide.size()), reinterpret_cast<jchar*>(wide.data()));
        return utf::narrow(wide);
    }
    jstring string(std::string_view value) {
        if (failed_) return nullptr;
        const auto wide = utf::widen(value);
        return env_->NewString(reinterpret_cast<const jchar*>(wide.data()), static_cast<jsize>(wide.size()));
    }
    jclass type(const char* name) {
        const auto found = failed_ ? nullptr : env_->FindClass(name);
        if (!failed_) caught();
        return found;
    }
    jobject create(const char* name, const char* signature, ...) {
        const auto clazz = type(name);
        const auto method = failed_ ? nullptr : env_->GetMethodID(clazz, "<init>", signature);
        if (failed_ || caught()) return nullptr;
        va_list arguments;
        va_start(arguments, signature);
        const auto result = env_->NewObjectV(clazz, method, arguments);
        va_end(arguments);
        return caught() ? nullptr : result;
    }
    template <class T = jobject>
    T callStatic(const char* name, const char* method, const char* signature, ...) {
        const auto clazz = type(name);
        const auto id = failed_ ? nullptr : env_->GetStaticMethodID(clazz, method, signature);
        if (failed_ || caught()) return T();
        va_list arguments;
        va_start(arguments, signature);
        T result{};
        if constexpr (std::is_same_v<T, jint>) result = env_->CallStaticIntMethodV(clazz, id, arguments);
        else result = env_->CallStaticObjectMethodV(clazz, id, arguments);
        va_end(arguments);
        return caught() ? T() : result;
    }
    jobject constant(const char* name, const char* field, const char* signature) { // Value of an enum.
        const auto clazz = type(name);
        const auto id = failed_ ? nullptr : env_->GetStaticFieldID(clazz, field, signature);
        return failed_ || caught() ? nullptr : env_->GetStaticObjectField(clazz, id);
    }
    // T: jobject, jint, jfloat, jboolean or void.
    template <class T = void>
    T call(jobject object, const char* name, const char* signature, ...) {
        jmethodID method = nullptr;
        if (!failed_ && !object) { failed_ = true; error_ = std::string("No object for ") + name; }
        if (!failed_) {
            const auto clazz = env_->GetObjectClass(object);
            method = env_->GetMethodID(clazz, name, signature);
            env_->DeleteLocalRef(clazz); // Otherwise a long loop would pile them up.
            caught();
        }
        if (failed_) return T();
        va_list arguments;
        va_start(arguments, signature);
        if constexpr (std::is_void_v<T>) { env_->CallVoidMethodV(object, method, arguments); va_end(arguments); caught(); }
        else {
            T result;
            if constexpr (std::is_same_v<T, jint>) result = env_->CallIntMethodV(object, method, arguments);
            else if constexpr (std::is_same_v<T, jboolean>) result = env_->CallBooleanMethodV(object, method, arguments);
            else if constexpr (std::is_same_v<T, jfloat>) result = env_->CallFloatMethodV(object, method, arguments);
            else result = env_->CallObjectMethodV(object, method, arguments);
            va_end(arguments);
            return caught() ? T() : result;
        }
    }
    jbyteArray bytes(std::span<const std::uint8_t> data) {
        if (failed_) return nullptr;
        const auto array = env_->NewByteArray(static_cast<jsize>(data.size()));
        if (caught() || !array) return nullptr;
        env_->SetByteArrayRegion(array, 0, static_cast<jsize>(data.size()), reinterpret_cast<const jbyte*>(data.data()));
        return array;
    }
};

}
