#pragma once
// Receives every Unity frame, once the game has moved the head and controllers.
#include "custom-types/shared/macros.hpp"
#include "UnityEngine/MonoBehaviour.hpp"

DECLARE_CLASS_CODEGEN(QuestBroadcast, Ticker, UnityEngine::MonoBehaviour) {
    DECLARE_INSTANCE_METHOD(void, LateUpdate);
};
