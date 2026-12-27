#include "game_audio.hpp"
#include "log.hpp"
#include "UnityEngine/AudioListener.hpp"
#include "UnityEngine/AudioSettings.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include <atomic>

DEFINE_TYPE(QuestBroadcast, AudioTap);

namespace broadcast::audio {
namespace {
std::atomic<Receiver> receiver_;
UnityW<QuestBroadcast::AudioTap> tap;
UnityW<UnityEngine::AudioListener> listener;
}

int sampleRate() { return UnityEngine::AudioSettings::get_outputSampleRate(); }

void follow(Receiver receiver) {
    receiver_ = receiver;
    if (tap && listener && listener->get_isActiveAndEnabled()) return;
    release();
    receiver_ = receiver;
    listener = UnityEngine::Object::FindObjectOfType<UnityEngine::AudioListener*>();
    if (!listener) return;
    tap = listener->get_gameObject()->AddComponent<QuestBroadcast::AudioTap*>();
}

void release() {
    receiver_ = nullptr;
    if (tap) UnityEngine::Object::Destroy(tap.ptr());
    tap = nullptr;
    listener = nullptr;
}

}

// Audio thread. It does not change the samples: it only copies them.
void QuestBroadcast::AudioTap::OnAudioFilterRead(ArrayW<float> data, int channels) {
    if (const auto receive = broadcast::audio::receiver_.load()) receive(data.begin(), static_cast<int>(data.size()), channels);
}
