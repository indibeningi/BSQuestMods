#pragma once
// The mod's own camera for the stream: smoothed first person or a fixed point in the room.
// It draws the scene again, so it costs performance; with "What you see" it is not used.
#include "frame_guard.hpp"
#include "openxr_capture.hpp"
#include "settings.hpp"

namespace UnityEngine { class Texture; }

namespace broadcast::scene_camera {

// Main thread, once per frame. `receive` gets the image on the render thread.
void tick(const CameraSettings& settings, const VideoSettings& video, const CameraEffort& effort, bool live, bool preview, openxr::Callback receive);
void placeHere(CameraSettings& settings); // Leaves it where your head is, looking at the same thing.
UnityEngine::Texture* preview(); // Null if it is not drawing.
int panelLayer(bool hidden); // Panel layer: one that this camera does not draw, or the normal interface one.
void forget();

}
