#pragma once
#include <string>
#include <string_view>

namespace PlaylistCore::Files {
// Turns a playlist title into one valid file name, without the extension. A title
// such as "vivid/stasis Map Pack" is not a folder and a file: it could not be saved,
// and mods that download the playlist crashed when it was missing afterwards.
inline std::string SafeFileTitle(std::string_view title) {
    std::string name;
    name.reserve(title.size());
    for (const char c : title) {
        const auto byte = static_cast<unsigned char>(c);
        const bool invalid = byte < 0x20 || byte == 0x7f || std::string_view("/\\:*?\"<>|").find(c) != std::string_view::npos;
        name += invalid ? '_' : c;
    }
    // Names are limited to 255 bytes: leave room for the extension, the prefix that
    // makes them unique and the suffix of the temporary file. Do not split a character.
    constexpr size_t limit = 160;
    if (name.size() > limit) {
        size_t end = limit;
        while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xc0) == 0x80) --end;
        name.resize(end);
    }
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    if (name.empty()) return "Playlist";
    if (name.front() == '.') name.front() = '_';
    return name;
}
}
