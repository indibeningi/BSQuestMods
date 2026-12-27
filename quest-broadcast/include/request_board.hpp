#pragma once
// Request window opened from the chat: where each thing is and what was pressed.
// In panel units, with the origin at the top left.
#include "quick_panel.hpp"

namespace broadcast::board {

using quick::Box;
constexpr float width = 400, rowTop = 92, rowHeight = 92, height = 410, chatHeader = 40;
constexpr int rows = 3;

enum class Action { None, Close, Open, Queue, Saved, Previous, Next, Main, Keep, Remove, Block };
struct Hit { Action action = Action::None; int row = -1; bool operator==(const Hit&) const = default; };

constexpr Box close{352, 6, 40, 36}, openings{232, 6, 112, 36}, queue{8, 50, 190, 34}, saved{202, 50, 190, 34}, previous{8, 370, 70, 34}, next{322, 370, 70, 34};
constexpr Box cover{8, 8, 70, 70}, mainButton{86, 48, 104, 32}, keep{194, 48, 76, 32}, remove{274, 48, 60, 32}, block{338, 48, 54, 32}; // Inside its row.
constexpr float topOf(int row) { return rowTop + rowHeight * static_cast<float>(row); }

inline Hit hit(float x, float y) {
    constexpr struct { const Box& box; Action action; } fixed[]{{close, Action::Close}, {openings, Action::Open}, {queue, Action::Queue}, {saved, Action::Saved}, {previous, Action::Previous}, {next, Action::Next}};
    for (const auto& [box, action] : fixed) if (box.contains(x, y)) return {action, -1};
    constexpr struct { const Box& box; Action action; } inRow[]{{mainButton, Action::Main}, {keep, Action::Keep}, {remove, Action::Remove}, {block, Action::Block}};
    for (int row = 0; row < rows; ++row) for (const auto& [box, action] : inRow) if (box.contains(x, y - topOf(row))) return {action, row};
    return {};
}

// The chat header grows with its text size, and so does its button.
constexpr float headerScale(float textScale) { return std::clamp(textScale, 1.f, 1.6f); }
constexpr Box openButton(float textScale) { const float k = headerScale(textScale); return {width - 8 - 104 * k, 5 * k, 104 * k, 30 * k}; }

}
