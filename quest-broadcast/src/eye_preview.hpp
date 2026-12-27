#pragma once
// Preview of "What you see": the same crop the audience will receive, in small.
// It only works while its menu page is open; in a level it does not exist.
#include "openxr_capture.hpp"
#include "settings.hpp"

namespace UnityEngine { class Texture; }

namespace broadcast::eye_preview {

void tick(bool visible, const VideoSettings& video); // Main thread.
bool active(); // Needs the eye images to arrive.
UnityEngine::Texture* texture(); // Null if stopped.
void forget();
void onEyeImage(const EyeImage& eye) noexcept; // Render thread.

}
