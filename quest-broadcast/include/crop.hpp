#pragma once
// 16:9 crop of the eye image, centred on the optical axis (not on the texture:
// each eye's field of view is asymmetric).
#include <algorithm>
#include <array>
#include <cmath>

namespace broadcast {

// Tangents of the edges. Normally left and down are negative; if up < down,
// the image is upside down and the crop comes out flipped to straighten it.
struct Fov { float left, right, down, up; };

// Origin and size in 0-1 image coordinates. The size can be negative.
struct Crop { float u = 0, v = 0, width = 1, height = 1; };

namespace crop_detail {
constexpr float radians = 3.14159265f / 180;
inline bool usable(Fov fov) { return fov.right - fov.left > 0.01f && std::fabs(fov.up - fov.down) > 0.01f; }
// Half width of the largest crop centred on `centerX`, `centerY` that does not exceed `degrees` vertically.
inline float halfWidth(Fov fov, float centerX, float centerY, float aspect, float degrees) {
    const float low = std::min(fov.down, fov.up), high = std::max(fov.down, fov.up);
    return std::min({centerX - fov.left, fov.right - centerX, std::min(centerY - low, high - centerY) * aspect, std::tan(degrees / 2 * radians) * aspect});
}
inline Crop crop(Fov fov, float centerX, float centerY, float halfX, float aspect) {
    const float spanX = fov.right - fov.left, spanY = fov.up - fov.down, halfY = halfX / aspect;
    // With the image upside down, spanY is negative and so is the height: that straightens it.
    return {(centerX - halfX - fov.left) / spanX, (centerY - halfY - fov.down) / spanY, 2 * halfX / spanX, 2 * halfY / spanY};
}
// Far from the centre there is almost no image left: move closer just enough to keep a quarter of the height.
inline float centerY(Fov fov, float tilt) {
    const float low = std::min(fov.down, fov.up), high = std::max(fov.down, fov.up), margin = (high - low) / 8;
    return std::clamp(std::tan(tilt * radians), low + margin, high - margin);
}
}

// `degrees`: requested vertical field of view; it is limited to what fits. `tilt`: degrees upwards.
inline Crop cropFor(Fov fov, float aspect, float degrees, float tilt = 0) {
    if (!crop_detail::usable(fov)) return {};
    const float y = crop_detail::centerY(fov, tilt);
    return crop_detail::crop(fov, 0, y, crop_detail::halfWidth(fov, 0, y, aspect, degrees), aspect);
}
// Vertical field of view actually obtained, in degrees.
inline float visibleFov(Fov fov, float aspect, float degrees, float tilt) {
    if (!crop_detail::usable(fov)) return 0;
    return 2 * std::atan(crop_detail::halfWidth(fov, 0, crop_detail::centerY(fov, tilt), aspect, degrees) / aspect) / crop_detail::radians;
}

}
