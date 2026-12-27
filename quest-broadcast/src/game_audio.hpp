#pragma once
// Game sound already mixed: a filter on the object that "listens" in each scene.
#include "custom-types/shared/macros.hpp"
#include "UnityEngine/MonoBehaviour.hpp"

DECLARE_CLASS_CODEGEN(QuestBroadcast, AudioTap, UnityEngine::MonoBehaviour) {
    DECLARE_INSTANCE_METHOD(void, OnAudioFilterRead, ArrayW<float> data, int channels);
};

namespace broadcast::audio {

using Receiver = void (*)(const float* samples, int count, int channels) noexcept;
int sampleRate();
// On the main thread and every so often: the game changes "listener" with each scene.
void follow(Receiver receiver);
void release();

}
