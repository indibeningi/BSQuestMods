#pragma once
// First person in the style of Camera2 (PC): head rotation and head movement are smoothed
// separately, and the offset between the camera and you turns with the smoothed rotation, not the head.
#include "stabilizer.hpp"

namespace broadcast {

struct Pose {
    rotation::Vector position{};
    Rotation turn{0, 0, 0, 1};
};

// Two filters in a chain, each with half of the delay: it starts and stops without jerks, and much
// less shake gets through than with a single one.
class Follower {
    Pose half_, out_;
    bool placed_ = false;

public:
    static constexpr float jump = 1.5f; // Metres at once: you were repositioned, you did not move.
    void reset() { placed_ = false; }

    // `turnDelay` and `moveDelay`: seconds of lag behind the head; 0 keeps it glued.
    Pose update(const Pose& head, float turnDelay, float moveDelay, float seconds) {
        const float apart = std::hypot(head.position[0] - half_.position[0], head.position[1] - half_.position[1], head.position[2] - half_.position[2]);
        if (!placed_ || apart > jump) {
            half_ = out_ = head;
            placed_ = true;
            return out_;
        }
        const auto share = [seconds](float delay) { return delay <= 0.001f ? 1.f : 1 - std::exp(-std::max(seconds, 0.f) * 2 / delay); };
        const float turn = share(turnDelay), move = share(moveDelay);
        const auto towards = [move](rotation::Vector& from, const rotation::Vector& to) { for (std::size_t i = 0; i < 3; ++i) from[i] += (to[i] - from[i]) * move; };
        half_.turn = rotation::mix(half_.turn, head.turn, turn);
        out_.turn = rotation::mix(out_.turn, half_.turn, turn);
        towards(half_.position, head.position);
        towards(out_.position, half_.position);
        return out_;
    }
};

}
