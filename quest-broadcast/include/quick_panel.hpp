#pragma once
// Quick panel in the corner. So that a controller passing in front does not trigger anything, it has to
// be aimed at steadily for a while before it accepts presses; it closes itself when you stop aiming.
#include <algorithm>
#include <array>
#include <cstddef>

namespace broadcast::quick {

enum class Button { Microphone, Chat, Speech, Requests, Camera, Stop, Count, None = Count };

// In pixels of the open panel, with the origin at the top left.
struct Box { float x, y, width, height; bool contains(float px, float py) const { return px >= x && px < x + width && py >= y && py < y + height; } };
constexpr float panelWidth = 300, panelHeight = 330, header = 54, chipSize = 92;
constexpr std::array<Box, static_cast<std::size_t>(Button::Count)> boxes{{
    {12, 60, 134, 78}, {154, 60, 134, 78}, {12, 146, 134, 78}, {154, 146, 134, 78}, {12, 232, 134, 78}, {154, 232, 134, 78}}};
inline Button hit(float x, float y) {
    for (std::size_t i = 0; i < boxes.size(); ++i) if (boxes[i].contains(x, y)) return static_cast<Button>(i);
    return Button::None;
}

class FocusLock {
public:
    enum class State { Locked, Unlocked };
    struct Result { bool opened = false, closed = false; Button pressed = Button::None; };

private:
    State state_ = State::Locked;
    float focus_ = 0, away_ = 0, hold_ = 0;
    bool trigger_ = true; // A trigger that was already held does not count.
    static constexpr float closeAfter = 2.5f, forgive = 0.1f, stopHold = 1.5f;

public:
    State state() const { return state_; }
    float progress(float seconds) const { return state_ == State::Unlocked ? 1 : std::clamp(focus_ / seconds, 0.f, 1.f); }
    float stopping() const { return hold_ / stopHold; } // From 0 to 1 while "End" is held.
    void reset() { *this = {}; }

    // `pointing`: a controller is aiming at the panel now. `over`: button aimed at.
    Result update(float dt, float unlockSeconds, bool pointing, Button over, bool trigger) {
        Result result;
        dt = std::clamp(dt, 0.f, 0.1f); // No time is granted for free after a stall.
        if (state_ == State::Locked) {
            // A tremor of the hand does not force starting over, but passing in front does.
            away_ = pointing ? 0 : away_ + dt;
            if (pointing) focus_ += dt;
            else if (away_ > forgive) focus_ = 0;
            if (focus_ >= unlockSeconds) { state_ = State::Unlocked; focus_ = away_ = hold_ = 0; trigger_ = true; result.opened = true; }
            return result;
        }
        away_ = pointing ? 0 : away_ + dt;
        if (away_ > closeAfter) { reset(); result.closed = true; return result; }
        const bool pressed = trigger && !trigger_ && pointing;
        // Ending the stream requires holding the trigger.
        if (trigger && pointing && over == Button::Stop && (pressed || hold_ > 0)) {
            hold_ += dt;
            if (hold_ >= stopHold) { hold_ = 0; result.pressed = Button::Stop; }
        } else hold_ = 0;
        if (pressed && over != Button::Stop) result.pressed = over;
        trigger_ = trigger;
        return result;
    }
};

}
