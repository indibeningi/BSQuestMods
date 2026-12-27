#include "cards.hpp"
#include <algorithm>
#include <cstdio>

namespace broadcast::cards {
namespace {

using chat::Kind;
using paint::Color;
using paint::Painter;
using Run = Painter::Run;

// The first two are from the YouTube chat; the rest, from Material Icons (Apache 2.0).
constexpr const char* moderator = "M9.64589146,7.05569719 C9.83346524,6.562372 9.93617022,6.02722257 9.93617022,5.46808511 C9.93617022,3.00042984 7.93574038,1 5.46808511,1 C4.90894765,1 4.37379823,1.10270499 3.88047304,1.29027875 L6.95744681,4.36725249 L4.36725255,6.95744681 L1.29027875,3.88047305 C1.10270498,4.37379824 1,4.90894766 1,5.46808511 C1,7.93574038 3.00042984,9.93617022 5.46808511,9.93617022 C6.02722256,9.93617022 6.56237198,9.83346524 7.05569716,9.64589147 L12.4098057,15 L15,12.4098057 L9.64589146,7.05569719 Z";
constexpr const char* verified = "M9 16.2L4.8 12l-1.4 1.4L9 19 21 7l-1.4-1.4L9 16.2z";
constexpr const char* person = "M12 12c2.21 0 4-1.79 4-4s-1.79-4-4-4-4 1.79-4 4 1.79 4 4 4zm0 2c-2.67 0-8 1.34-8 4v2h16v-2c0-2.66-5.33-4-8-4z";
constexpr const char* mic = "M12 14c1.66 0 2.99-1.34 2.99-3L15 5c0-1.66-1.34-3-3-3S9 3.34 9 5v6c0 1.66 1.34 3 3 3zm5.3-3c0 3-2.54 5.1-5.3 5.1S6.7 14 6.7 11H5c0 3.41 2.72 6.23 6 6.72V21h2v-3.28c3.28-.48 6-3.3 6-6.72h-1.7z";
constexpr const char* micOff = "M19 11h-1.7c0 .74-.16 1.43-.43 2.05l1.23 1.23c.56-.98.9-2.09.9-3.28zm-4.02.17c0-.06.02-.11.02-.17V5c0-1.66-1.34-3-3-3S9 3.34 9 5v.18l5.98 5.99zM4.27 3L3 4.27l6.01 6.01V11c0 1.66 1.33 3 2.99 3 .22 0 .44-.03.65-.08l1.66 1.66c-.71.33-1.5.52-2.31.52-2.76 0-5.3-2.1-5.3-5.1H5c0 3.41 2.72 6.23 6 6.72V21h2v-3.28c.91-.13 1.77-.45 2.54-.9L19.73 21 21 19.73 4.27 3z";
constexpr const char* bubble = "M20 2H4c-1.1 0-1.99.9-1.99 2L2 22l4-4h14c1.1 0 2-.9 2-2V4c0-1.1-.9-2-2-2zM6 9h12v2H6V9zm8 5H6v-2h8v2zm4-6H6V6h12v2z";
constexpr const char* sound = "M3 9v6h4l5 5V4L7 9H3zm13.5 3c0-1.77-1.02-3.29-2.5-4.03v8.05c1.48-.73 2.5-2.25 2.5-4.02zM14 3.23v2.06c2.89.86 5 3.54 5 6.71s-2.11 5.85-5 6.71v2.06c4.01-.91 7-4.49 7-8.77s-2.99-7.86-7-8.77z";
constexpr const char* soundOff = "M16.5 12c0-1.77-1.02-3.29-2.5-4.03v2.21l2.45 2.45c.03-.2.05-.41.05-.63zm2.5 0c0 .94-.2 1.82-.54 2.64l1.51 1.51C20.63 14.91 21 13.5 21 12c0-4.28-2.99-7.86-7-8.77v2.06c2.89.86 5 3.54 5 6.71zM4.27 3L3 4.27 7.73 9H3v6h4l5 5v-6.73l4.25 4.25c-.67.52-1.42.93-2.25 1.18v2.06c1.38-.31 2.63-.95 3.69-1.81L19.73 21 21 19.73l-9-9L4.27 3zM12 4L9.91 6.09 12 8.18V4z";
constexpr const char* songs = "M15 6H3v2h12V6zm0 4H3v2h12v-2zM3 16h8v-2H3v2zM17 6v8.18c-.31-.11-.65-.18-1-.18-1.66 0-3 1.34-3 3s1.34 3 3 3 3-1.34 3-3V8h3V6h-5z";
constexpr const char* camera = "M17 10.5V7c0-.55-.45-1-1-1H4c-.55 0-1 .45-1 1v10c0 .55.45 1 1 1h12c.55 0 1-.45 1-1v-3.5l4 4v-11l-4 4z";
constexpr const char* square = "M6 6h12v12H6z";

constexpr Color white = 0xFFFFFFFF, soft = 0xB3FFFFFF, red = 0xFFFF4E45;

// The owner's name goes in a yellow label, which is drawn separately and goes in like one more emoji.
Run ownerChip(const chat::Message& message, float scale, float size) {
    Painter painter(scale);
    const float width = painter.measure(message.author, size, true) + 8 + (message.verified ? 16 : 0), height = size + 7;
    painter.begin(width, height);
    painter.box(0, 0, width, height, 2, 0xFFFFD600);
    painter.line(message.author, 4, height / 2, size, true, 0xDE000000);
    if (message.verified) painter.icon(verified, width - 17, height / 2 - 7, 14, 0xDE000000);
    return {{}, white, false, painter.picture(), width, height};
}
Run iconRun(const char* path, float grid, float size, Color color, float scale) {
    Painter painter(scale);
    painter.begin(size, size);
    painter.icon(path, 0, 0, size, color, grid);
    return {{}, white, false, painter.picture(), size, size};
}

void addAuthor(std::vector<Run>& out, const chat::Message& message, float scale, float k) {
    if (message.owner) out.push_back(ownerChip(message, scale, 13 * k));
    else out.push_back({message.author, message.moderator ? 0xFF5E84F1 : message.member ? 0xFF2BA640 : soft, true});
    const auto badge = [&](Run run) { out.push_back({"\xE2\x80\x89"}); out.push_back(std::move(run)); }; // Thin space.
    if (message.verified && !message.owner) badge(iconRun(verified, 24, 14 * k, 0xFF999999, scale));
    if (message.moderator) badge(iconRun(moderator, 16, 15 * k, 0xFF5E84F1, scale));
    if (const auto image = paint::load(message.badge)) badge({{}, white, false, image, 16 * k, 16 * k});
}
void addRuns(std::vector<Run>& out, const std::vector<chat::Run>& runs, Color color, float emoji) {
    for (const auto& run : runs) {
        const auto image = run.image.empty() ? nullptr : paint::load(run.image);
        if (image) { out.push_back({{}, color, false, image, emoji, emoji}); out.push_back({"\xE2\x80\x8A"}); }
        else out.push_back({run.image.empty() ? run.text : ":" + run.text + ":", color});
    }
}

// Super Chat, sticker or member: coloured header and body.
paint::Bitmap card(const chat::Message& message, float scale, float k) {
    const bool paid = message.kind != Kind::Member;
    const Color headerColor = paid ? message.headerColor | 0xFF000000 : 0xFF0A8043, bodyColor = paid ? message.bodyColor | 0xFF000000 : 0xFF0F9D58;
    const Color headerText = paid && message.headerText ? message.headerText : white, bodyText = paid && message.bodyText ? message.bodyText : white;
    constexpr float margin = 12, avatar = 40;
    const float inside = chatWidth - 2 * margin, textX = margin + 16 + avatar + 16, picture = message.picture.empty() ? 0 : 72;
    Painter painter(scale);
    std::vector<Run> head{{message.author, headerText & 0xB3FFFFFF, true}};
    if (const auto image = paint::load(message.badge)) { head.push_back({" "}); head.push_back({{}, white, false, image, 16 * k, 16 * k}); }
    head.push_back({"\n"});
    if (paid) head.push_back({message.amount, headerText, true});
    else if (message.headline.empty()) head.push_back({"New member", headerText, true});
    else addRuns(head, message.headline, headerText, 20 * k);
    const auto top = painter.layout(head, 14.5f * k, chatWidth - margin - 16 - textX - picture);
    std::vector<Run> body;
    addRuns(body, message.runs, bodyText, 24 * k);
    const auto bottom = body.empty() ? Painter::Layout{} : painter.layout(body, 15 * k, inside - 32);
    const float headHeight = std::max({top.height, avatar, picture}) + 16, height = headHeight + (body.empty() ? 0 : bottom.height + 16);
    painter.begin(chatWidth, height + 8);
    painter.box(margin, 4, inside, height, 8, bodyColor);
    painter.box(margin, 4, inside, headHeight, 8, headerColor);
    if (!body.empty()) painter.box(margin, 4 + headHeight - 8, inside, 8, 0, headerColor); // At the bottom, without rounded corners.
    painter.image(paint::load(message.photo), margin + 16, 4 + (headHeight - avatar) / 2, avatar, avatar, avatar / 2);
    painter.text(top, textX, 4 + (headHeight - top.height) / 2);
    if (picture > 0) painter.image(paint::load(message.picture), chatWidth - margin - 16 - picture, 4 + (headHeight - picture) / 2, picture, picture);
    if (!body.empty()) painter.text(bottom, margin + 16, 4 + headHeight + 8);
    return painter.finish();
}

}

paint::Bitmap message(const chat::Message& message, float scale, float k) {
    if (message.kind == Kind::Notice) return notice(message.plain(), scale, k, true);
    if (message.kind != Kind::Text && message.kind != Kind::Gift) return card(message, scale, k);
    const float avatar = 24 * k, textX = 16 + avatar + 12, picture = message.picture.empty() ? 0 : 48 * k;
    Painter painter(scale);
    std::vector<Run> runs;
    addAuthor(runs, message, scale, k);
    runs.push_back({"  "});
    addRuns(runs, message.runs, white, 24 * k);
    const auto text = painter.layout(runs, 13 * k, chatWidth - textX - 16 - picture);
    const float height = std::max({text.height, avatar, picture}) + 8;
    painter.begin(chatWidth, height);
    painter.box(16, 4, avatar, avatar, avatar / 2, 0x33FFFFFF);
    painter.image(paint::load(message.photo), 16, 4, avatar, avatar, avatar / 2);
    painter.text(text, textX, 4 + std::max(0.f, (avatar - text.height) / 2));
    if (picture > 0) painter.image(paint::load(message.picture), chatWidth - 16 - picture, 4, picture, picture);
    return painter.finish();
}

paint::Bitmap notice(const std::string& value, float scale, float k, bool youtube) {
    Painter painter(scale);
    const auto text = painter.layout({{value, 0xE6FFFFFF}}, 12.5f * k, chatWidth - 32 - 40);
    const float height = std::max(text.height, 20.f) + 12;
    painter.begin(chatWidth, height + 6);
    painter.box(16, 3, chatWidth - 32, height, 6, 0x29FFFFFF);
    if (youtube) { // Its round logo, the one it has in the chat.
        painter.box(24, 3 + height / 2 - 9, 18, 18, 9, 0xFFFF0000);
        painter.icon("M9.5 7.5v9l7-4.5z", 24, 3 + height / 2 - 9, 18, white);
    } else painter.icon(songs, 24, 3 + height / 2 - 9, 18, soft);
    painter.text(text, 50, 3 + (height - text.height) / 2);
    return painter.finish();
}

paint::Bitmap header(const Header& header, float scale, float textScale) {
    const float k = board::headerScale(textScale), height = board::chatHeader * k, middle = height / 2;
    const auto box = board::openButton(textScale);
    const float room = (header.button ? box.x : chatWidth) - 12;
    Painter painter(scale);
    painter.begin(chatWidth, height);
    painter.box(0, height - 1, chatWidth, 1, 0, 0x33FFFFFF);
    if (header.connected) {
        painter.box(16, middle - 4 * k, 8 * k, 8 * k, 4 * k, red);
        painter.line(header.button ? "Chat" : header.status, 16 + 14 * k, middle, 14 * k, true, white, 0, room - 16 - 14 * k - (header.viewers >= 0 ? 62 * k : 0));
        if (header.viewers >= 0) {
            const auto count = std::to_string(header.viewers);
            painter.line(count, room, middle, 14 * k, false, soft, 1);
            painter.icon(person, room - painter.measure(count, 14 * k, false) - 20 * k, middle - 8 * k, 16 * k, soft);
        }
    } else {
        const auto text = painter.layout({{header.status, 0xFFFFD166, true}}, 12 * k, room - 16, 2);
        painter.text(text, 16, middle - text.height / 2);
    }
    if (header.button) {
        painter.box(box.x, box.y, box.width, box.height, box.height / 2, header.over ? 0x66FFFFFF : header.requests > 0 ? 0xFF2B5FA8 : 0x33FFFFFF);
        if (header.focus > 0 && header.focus < 20) painter.box(box.x, box.y, std::max(box.height, box.width * static_cast<float>(header.focus) / 20), box.height, box.height / 2, 0x4DFFFFFF); // Fills up while you aim.
        painter.icon(songs, box.x + 8 * k, box.y + box.height / 2 - 9 * k, 18 * k, white);
        painter.line(header.requests > 0 ? "Requests " + std::to_string(std::min(header.requests, 99)) : "Requests", box.x + 29 * k, box.y + box.height / 2, 14 * k, true, white, 0, box.width - 34 * k);
    }
    return painter.finish();
}

paint::Bitmap requestBoard(const Board& state, float scale) {
    using board::Action;
    using requests::State;
    Painter painter(scale);
    painter.begin(board::width, board::height);
    painter.box(0, 0, board::width, board::height, 14, 0xF50F0F0F);
    const auto draw = [&](const board::Box& box, float top, const std::string& text, board::Hit hit, Color color, bool usable = true) {
        painter.box(box.x, top + box.y, box.width, box.height, 8, color);
        if (usable && state.over == hit) painter.box(box.x, top + box.y, box.width, box.height, 8, 0x40FFFFFF);
        painter.line(text, box.x + box.width / 2, top + box.y + box.height / 2, 14, true, usable ? white : 0x80FFFFFF, 0.5f, box.width - 6);
    };
    constexpr Color plain = 0xFF303030, blue = 0xFF2B5FA8, green = 0xFF1E7A3C, dark = 0xFF7A2A26;
    painter.icon(songs, 14, 14, 22, white);
    painter.line("Requests", 44, 25, 19, true, white);
    draw(board::openings, 0, state.open ? "Open" : "Closed", {Action::Open, -1}, state.open ? green : dark);
    draw(board::close, 0, "", {Action::Close, -1}, plain);
    painter.icon("M19 6.41L17.59 5 12 10.59 6.41 5 5 6.41 10.59 12 5 17.59 6.41 19 12 13.41 17.59 19 19 17.59 13.41 12z", board::close.x + 9, board::close.y + 7, 22, white);
    draw(board::queue, 0, "In queue  " + std::to_string(state.queue), {Action::Queue, -1}, state.showSaved ? plain : blue);
    draw(board::saved, 0, "Saved  " + std::to_string(state.saved), {Action::Saved, -1}, state.showSaved ? blue : plain);
    if (state.items.empty()) {
        const auto text = painter.layout({{state.showSaved ? "You have not saved any" : "Nobody has requested anything yet.\nIn the chat: !bsr and the map code", soft}}, 16, 340);
        painter.text(text, (board::width - text.width) / 2, 200);
    }
    for (int row = 0; row < static_cast<int>(state.items.size()); ++row) {
        const auto& item = state.items[static_cast<std::size_t>(row)];
        const float top = board::topOf(row);
        painter.box(4, top + 2, board::width - 8, board::rowHeight - 4, 8, 0x14FFFFFF);
        painter.box(board::cover.x, top + board::cover.y + 3, board::cover.width, board::cover.height, 6, 0x33FFFFFF);
        painter.image(paint::load(item.song.cover), board::cover.x, top + board::cover.y + 3, board::cover.width, board::cover.height, 6);
        painter.line(item.song.name, 86, top + 16, 16, true, white, 0, 304);
        char numbers[80];
        std::snprintf(numbers, sizeof numbers, "%d:%02d   %.1f nps   %d %%   ", item.song.seconds / 60, item.song.seconds % 60, item.song.nps, static_cast<int>(item.song.score * 100));
        const auto details = painter.layout({{item.problem.empty() ? numbers : item.problem + "   ", item.problem.empty() ? soft : 0xFFFF8C82}, {item.user, 0xFF66C7FF, true}}, 13, 304, 1);
        painter.text(details, 86, top + 36 - details.height / 2);
        const bool downloading = item.state == State::Downloading;
        const auto percent = static_cast<int>(item.progress * 100);
        draw(board::mainButton, top, downloading ? std::to_string(percent) + " %" : item.state == State::Ready ? "Play" : item.state == State::Failed ? "Retry" : "Download", {Action::Main, row}, downloading ? plain : item.state == State::Ready ? green : blue, !downloading);
        if (downloading) painter.box(board::mainButton.x, top + board::mainButton.y + board::mainButton.height - 4, board::mainButton.width * item.progress, 4, 2, 0xFF66C7FF);
        draw(board::keep, top, item.saved ? "Queue" : "Save", {Action::Keep, row}, plain);
        draw(board::remove, top, "Remove", {Action::Remove, row}, plain);
        draw(board::block, top, state.confirm == item.song.key ? "Sure?" : "Ban", {Action::Block, row}, state.confirm == item.song.key ? dark : plain);
    }
    if (state.pages > 1) {
        draw(board::previous, 0, "<", {Action::Previous, -1}, plain, state.page > 0);
        draw(board::next, 0, ">", {Action::Next, -1}, plain, state.page + 1 < state.pages);
    }
    painter.line(!state.note.empty() ? state.note : state.pages > 1 ? std::to_string(state.page + 1) + " of " + std::to_string(state.pages) : "", board::width / 2, 387, 14, false, soft, 0.5f, 230);
    return painter.finish();
}

paint::Bitmap chip(const Quick& state, float scale) {
    using quick::chipSize;
    constexpr float middle = chipSize / 2;
    Painter painter(scale);
    painter.begin(chipSize, chipSize);
    painter.box(6, 6, chipSize - 12, chipSize - 12, (chipSize - 12) / 2, 0xD9181818);
    painter.icon(state.microphone ? mic : micOff, middle - 15, 20, 30, state.microphone ? red : soft);
    painter.line(state.time, middle, 63, 13, true, state.live ? white : 0xFFFFD166, 0.5f);
    painter.ring(middle, middle, middle - 5, 4, 1, 0x40FFFFFF);
    if (state.progress > 0) painter.ring(middle, middle, middle - 5, 6, static_cast<float>(state.progress) / 20, white);
    if (state.waiting > 0) { // Requests waiting.
        painter.box(chipSize - 30, 0, 28, 28, 14, 0xFF3EA6FF);
        painter.line(std::to_string(std::min(state.waiting, 99)), chipSize - 16, 14, 14, true, 0xFF0F0F0F, 0.5f);
    }
    return painter.finish();
}

paint::Bitmap panel(const Quick& state, float scale) {
    using quick::Button;
    Painter painter(scale);
    painter.begin(quick::panelWidth, quick::panelHeight);
    painter.box(0, 0, quick::panelWidth, quick::panelHeight, 16, 0xEB0F0F0F);
    painter.box(18, 24, 10, 10, 5, state.live ? red : 0xFFFFD166);
    painter.line((state.live ? "LIVE  " : "") + state.time, 38, 29, 17, true, white);
    static constexpr const char* cameras[]{"View: headset", "View: behind", "View: fixed"};
    const auto draw = [&](Button button, const char* icon, const std::string& text, bool on, Color accent) {
        const auto& box = quick::boxes[static_cast<std::size_t>(button)];
        const bool over = state.over == button;
        painter.box(box.x, box.y, box.width, box.height, 12, on ? accent : over ? 0x4DFFFFFF : 0x1FFFFFFF);
        if (on && over) painter.box(box.x, box.y, box.width, box.height, 12, 0x33FFFFFF);
        if (button == Button::Stop && state.stopping > 0) painter.box(box.x, box.y, std::max(24.f, box.width * static_cast<float>(state.stopping) / 20), box.height, 12, red);
        painter.icon(icon, box.x + box.width / 2 - 16, box.y + 9, 32, white);
        painter.line(text, box.x + box.width / 2, box.y + 58, 14, true, white, 0.5f, box.width - 8);
    };
    draw(Button::Microphone, state.microphone ? mic : micOff, state.microphone ? "They hear you" : "Muted", state.microphone, 0xFFCC2A22);
    draw(Button::Chat, bubble, "Chat", state.chat, 0xFF2B5FA8);
    draw(Button::Speech, state.speech ? sound : soundOff, "Read chat", state.speech, 0xFF2B5FA8);
    draw(Button::Requests, songs, state.requests ? "Requests: on" : "Requests: off", state.requests, 0xFF2B5FA8);
    draw(Button::Camera, camera, cameras[std::clamp(state.camera, 0, 2)], false, 0);
    draw(Button::Stop, square, state.stopping > 0 ? "Hold..." : "End", false, 0);
    return painter.finish();
}

}
