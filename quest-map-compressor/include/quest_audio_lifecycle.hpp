#pragma once
#include <chrono>

namespace qmc::quest {
// Call on Unity's main thread after custom-types registration.
void ensureAudioLifecycle();
std::chrono::steady_clock::time_point activeAudioTime();
bool audioApplicationActive();
}
