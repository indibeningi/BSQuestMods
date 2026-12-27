#pragma once
// Notifies every time the game finishes the eye image, right before handing it to the headset.
#include "stabilizer.hpp"
#include <cstdint>
#include <string>

namespace broadcast {

struct EyeView {
    int layer;
    int x, y, width, height; // Region drawn inside the texture.
    Fov fov;
};
// Finished eye image. Only valid during the notification.
struct EyeImage {
    std::uint32_t texture; // OpenGL ES texture.
    EyeView left, right;
    float separation; // Metres between the eyes; 0 if `right` is not in this texture.
    Rotation rotation{}; // Where the left eye is looking.
    bool scene = false; // From the mod's own camera: it already has the shape of the video and arrives at its own pace.
};

namespace openxr {

using Callback = void (*)(const EyeImage&) noexcept;
// Changes three pointers in OVRPlugin's table; it patches no code. false: nothing was touched.
bool install(Callback callback);
void uninstall();
std::string diagnostics();

}
}
