#include "microphone.hpp"
#include "java_calls.hpp"
#include "log.hpp"
#include <aaudio/AAudio.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace broadcast::microphone {
namespace {

constexpr const char* wanted = "android.permission.RECORD_AUDIO";
AAudioStream* stream = nullptr;
std::atomic<VoiceRing*> ring_{nullptr};
std::atomic<float> gain_{1}, level_{0};
std::atomic<bool> lost{false};

aaudio_data_callback_result_t receive(AAudioStream*, void*, void* data, std::int32_t frames) {
    const auto* samples = static_cast<const float*>(data);
    const float gain = gain_;
    std::array<float, 256> block;
    float peak = 0;
    for (std::int32_t at = 0; at < frames;) {
        const auto count = std::min<std::int32_t>(static_cast<std::int32_t>(block.size()), frames - at);
        for (std::int32_t i = 0; i < count; ++i) {
            block[static_cast<std::size_t>(i)] = std::tanh(samples[at + i] * gain); // A shout is rounded instead of clipping.
            peak = std::max(peak, std::fabs(block[static_cast<std::size_t>(i)]));
        }
        if (auto* ring = ring_.load()) ring->push({block.data(), static_cast<std::size_t>(count)});
        at += count;
    }
    level_ = std::max(peak, level_ * 0.95f);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

jobject application(java::Calls& java) { return java.callStatic("android/app/ActivityThread", "currentApplication", "()Landroid/app/Application;"); }

}

Permission permission() {
    java::Calls java;
    const auto app = application(java);
    if (java.call<jint>(app, "checkSelfPermission", "(Ljava/lang/String;)I", java.string(wanted)) == 0 && java.ok()) return Permission::Granted;
    const auto name = java.call<jobject>(app, "getPackageName", "()Ljava/lang/String;");
    const auto manager = java.call<jobject>(app, "getPackageManager", "()Landroid/content/pm/PackageManager;");
    const auto info = java.call<jobject>(manager, "getPackageInfo", "(Ljava/lang/String;I)Landroid/content/pm/PackageInfo;", name, 4096); // GET_PERMISSIONS
    if (!java.ok() || !info) return Permission::Undeclared;
    const auto list = static_cast<jobjectArray>(java->GetObjectField(info, java->GetFieldID(java->GetObjectClass(info), "requestedPermissions", "[Ljava/lang/String;")));
    for (jsize i = 0, count = list ? java->GetArrayLength(list) : 0; i < count; ++i) {
        const auto item = static_cast<jstring>(java->GetObjectArrayElement(list, i));
        if (java.text(item) == wanted) return Permission::Missing;
        java->DeleteLocalRef(item);
    }
    return Permission::Undeclared;
}

void ask() {
    java::Calls java;
    // The game classes are not in the class loader of native threads.
    const auto loader = java.call<jobject>(application(java), "getClassLoader", "()Ljava/lang/ClassLoader;");
    const auto player = static_cast<jclass>(java.call<jobject>(loader, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;", java.string("com.unity3d.player.UnityPlayer")));
    if (!java.ok()) { LOG_ERROR("Permission: %s", java.error().c_str()); return; }
    const auto activity = java->GetStaticObjectField(player, java->GetStaticFieldID(player, "currentActivity", "Landroid/app/Activity;"));
    const auto list = java->NewObjectArray(1, java.type("java/lang/String"), java.string(wanted));
    java.call(activity, "requestPermissions", "([Ljava/lang/String;I)V", list, 7);
    if (!java.ok()) LOG_ERROR("Permission: %s", java.error().c_str());
}

bool open(VoiceRing* ring, int rate, float gain, std::string& error) {
    close();
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) { error = "Android will not open the microphone"; return false; }
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setSampleRate(builder, rate);
    AAudioStreamBuilder_setInputPreset(builder, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION); // With echo cancellation: the speakers are right next to it.
    AAudioStreamBuilder_setDataCallback(builder, receive, nullptr);
    AAudioStreamBuilder_setErrorCallback(builder, [](AAudioStream*, void*, aaudio_result_t) { lost = true; }, nullptr);
    gain_ = gain;
    level_ = 0;
    lost = false;
    ring_ = ring;
    if (ring) ring->clear();
    auto result = AAudioStreamBuilder_openStream(builder, &stream);
    AAudioStreamBuilder_delete(builder);
    if (result == AAUDIO_OK) result = AAudioStream_requestStart(stream);
    if (result == AAUDIO_OK) return true;
    error = std::string("The microphone did not open: ") + AAudio_convertResultToText(result);
    close();
    return false;
}

void close() {
    if (stream) { AAudioStream_requestStop(stream); AAudioStream_close(stream); } // On return, there are no more prompts.
    stream = nullptr;
    level_ = 0;
    if (auto* ring = ring_.exchange(nullptr)) ring->clear();
}

bool isOpen() { return stream && !lost; }
void setGain(float gain) { gain_ = gain; }
float level() { return level_; }

}
