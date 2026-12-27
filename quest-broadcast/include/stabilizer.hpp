#pragma once
// Removes head shake without drawing anything again: chooses which part of the eye image
// is copied, and with what rotation, so that it points where a calmer head would look.
#include "crop.hpp"
#include <algorithm>
#include <array>
#include <cmath>

namespace broadcast {

// As in OpenXR: Y up and -Z forward. All zero: unknown.
struct Rotation {
    float x = 0, y = 0, z = 0, w = 0;
    bool known() const { return x * x + y * y + z * z + w * w > 0.5f; }
};
namespace rotation {
using Vector = std::array<float, 3>;
inline Rotation multiply(Rotation a, Rotation b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Rotation inverse(Rotation q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Rotation normalize(Rotation q) {
    const float size = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return {q.x / size, q.y / size, q.z / size, q.w / size};
}
inline float angle(Rotation a, Rotation b) { return 2 * std::acos(std::min(1.f, std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w))); }
// Between close rotations, blending and normalising is indistinguishable from Slerp.
inline Rotation mix(Rotation a, Rotation b, float amount) {
    const float side = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -amount : amount, rest = 1 - amount;
    return normalize({a.x * rest + b.x * side, a.y * rest + b.y * side, a.z * rest + b.z * side, a.w * rest + b.w * side});
}
inline Vector apply(Rotation q, Vector v) {
    const Vector t{2 * (q.y * v[2] - q.z * v[1]), 2 * (q.z * v[0] - q.x * v[2]), 2 * (q.x * v[1] - q.y * v[0])};
    return {v[0] + q.w * t[0] + q.y * t[2] - q.z * t[1], v[1] + q.w * t[1] + q.z * t[0] - q.x * t[2], v[2] + q.w * t[2] + q.x * t[1] - q.y * t[0]};
}
inline Rotation euler(float pitch, float yaw, float roll) { // Radians: roll, then pitch, then yaw.
    const auto half = [](float x, float y, float z, float angle) { const float s = std::sin(angle / 2); return Rotation{x * s, y * s, z * s, std::cos(angle / 2)}; };
    return multiply(multiply(half(0, 1, 0, yaw), half(1, 0, 0, pitch)), half(0, 0, 1, roll));
}
// Levels up to `most` radians of roll; whatever exceeds that stays.
inline Rotation level(Rotation q, float most) {
    const auto forward = apply(q, {0, 0, -1}), right = apply(q, {1, 0, 0});
    if (std::fabs(forward[1]) > 0.9f) return q;
    const float pitch = std::asin(forward[1]), yaw = std::atan2(-forward[0], -forward[2]);
    const auto flat = euler(pitch, yaw, 0), left = inverse(flat);
    const auto seen = apply(left, right);
    const float roll = std::atan2(seen[1], seen[0]);
    return multiply(flat, euler(0, 0, roll - std::clamp(roll, -most, most)));
}
// Where it will be in the next frame if it keeps turning the same way. A jump is not followed.
inline Rotation predict(Rotation before, Rotation now) {
    if (!before.known() || !now.known() || angle(before, now) > 0.2f) return now;
    return normalize(multiply(multiply(now, inverse(before)), now));
}
}

// From the output image (0-1) to the eye image (0-1), in homogeneous coordinates: the first
// two must be divided by the third. Column-major, as OpenGL wants them.
using Warp = std::array<float, 9>;
inline Warp warpFor(const Crop& crop) { return {crop.width, 0, 0, 0, crop.height, 0, crop.u, crop.v, 1}; }

struct SteadySettings { float amount = 0; bool level = false; };

class Stabilizer {
    Rotation view_;

public:
    void reset() { view_ = {}; }

    Warp update(Fov fov, float aspect, float degrees, float tilt, SteadySettings settings, Rotation eye, float seconds) {
        if (settings.amount <= 0.01f || !eye.known() || !crop_detail::usable(fov)) { reset(); return warpFor(cropFor(fov, aspect, degrees, tilt)); }
        eye = rotation::normalize(eye);
        // What is kept at the edges is how far the image can move without going outside.
        const float margin = 0.03f + 0.09f * settings.amount;
        const float low = std::min(fov.down, fov.up), high = std::max(fov.down, fov.up);
        const Fov inside{fov.left + margin, fov.right - margin, low + margin, high - margin};
        const float middle = crop_detail::centerY(inside, tilt), halfX = crop_detail::halfWidth(inside, 0, middle, aspect, degrees), halfY = halfX / aspect;

        const auto wanted = settings.level ? rotation::level(eye, 0.09f) : eye;
        if (!view_.known()) view_ = wanted;
        // A tremor barely moves it; a real turn drags it faster and faster.
        const float away = rotation::angle(view_, wanted) / 0.06f;
        view_ = rotation::mix(view_, wanted, 1 - std::exp(-std::clamp(seconds, 0.f, 0.5f) * (1 + away * away) / (0.08f + 0.6f * settings.amount)));

        const auto fits = [&](Rotation turn) {
            for (const float x : {-halfX, halfX}) for (const float y : {middle - halfY, middle + halfY}) {
                const auto at = rotation::apply(turn, {x, y, -1});
                if (at[2] > -0.1f) return false;
                const float right = at[0] / -at[2], up = at[1] / -at[2];
                if (right < fov.left || right > fov.right || up < low || up > high) return false;
            }
            return true;
        };
        const auto back = rotation::inverse(eye);
        if (!fits(rotation::multiply(back, view_))) { // Moves towards the head just enough not to go outside.
            float reach = 0, over = 1;
            for (int i = 0; i < 8; ++i) { const float half = (reach + over) / 2; (fits(rotation::multiply(back, rotation::mix(eye, view_, half))) ? reach : over) = half; }
            view_ = rotation::mix(eye, view_, reach);
        }
        const auto turn = rotation::multiply(back, view_);
        const auto column = [&](rotation::Vector v) { // Direction in the eye and, from there, position in its image.
            const auto at = rotation::apply(turn, v);
            return rotation::Vector{(at[0] + fov.left * at[2]) / (fov.right - fov.left), (at[1] + fov.down * at[2]) / (fov.up - fov.down), -at[2]};
        };
        const auto right = column({2 * halfX, 0, 0}), up = column({0, 2 * halfY, 0}), corner = column({-halfX, middle - halfY, -1});
        return {right[0], right[1], right[2], up[0], up[1], up[2], corner[0], corner[1], corner[2]};
    }
};

}
