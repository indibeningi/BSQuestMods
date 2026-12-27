#pragma once
// Everything shown on the panels: chat messages looking like YouTube's, header and quick panel.
#include "chat.hpp"
#include "painter.hpp"
#include "quick_panel.hpp"
#include "request_board.hpp"
#include "requests.hpp"
#include <string>

namespace broadcast::cards {

constexpr float chatWidth = 400; // In the same units as the chat page.

paint::Bitmap message(const chat::Message& message, float scale, float textScale);
paint::Bitmap notice(const std::string& text, float scale, float textScale, bool youtube = false); // Notices from the mod inside the chat.

struct Header {
    std::string status;
    int viewers = -1;
    bool connected = false;
    int requests = 0;
    bool button = false, over = false; // "Requests" button, and whether it is aimed at.
    int focus = 0; // From 0 to 20: how long until it can be pressed.
    bool operator==(const Header&) const = default;
};
paint::Bitmap header(const Header& header, float scale, float textScale);

struct Board {
    std::vector<requests::Request> items; // The ones on this page.
    int page = 0, pages = 1, queue = 0, saved = 0;
    bool showSaved = false, open = true;
    std::string note, confirm; // `confirm`: the request whose ban is waiting for another press.
    board::Hit over;
};
paint::Bitmap requestBoard(const Board& state, float scale);

struct Quick {
    bool microphone = false, chat = false, speech = false, requests = false, live = false;
    int camera = 0, waiting = 0, progress = 0, stopping = 0; // The last two, from 0 to 20.
    quick::Button over = quick::Button::None;
    std::string time;
    bool operator==(const Quick&) const = default;
};
paint::Bitmap chip(const Quick& state, float scale);
paint::Bitmap panel(const Quick& state, float scale);

}
