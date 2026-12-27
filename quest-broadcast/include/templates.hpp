#pragma once
// Templates for the stream title and description.
#include <array>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace broadcast {

struct Moment {
    int year, month /* 1-12 */, day, weekday /* 0 = Sunday */, hour, minute;
};

inline std::string expand(std::string_view text, const Moment& m, int session) {
    static constexpr std::array<const char*, 7> days{"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static constexpr std::array<const char*, 12> months{"January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"};
    const auto value = [&](std::string_view name) -> std::string {
        char buffer[32];
        if (name == "date") { std::snprintf(buffer, sizeof buffer, "%02d/%02d/%04d", m.day, m.month, m.year); return buffer; }
        if (name == "time") { std::snprintf(buffer, sizeof buffer, "%02d:%02d", m.hour, m.minute); return buffer; }
        if (name == "day" && m.weekday >= 0 && m.weekday < 7) return days[m.weekday];
        if (name == "month" && m.month >= 1 && m.month <= 12) return months[m.month - 1];
        if (name == "year") return std::to_string(m.year);
        if (name == "session") return std::to_string(session);
        if (name == "break") return "\n"; // The in-game keyboard has no Enter key.
        return {};
    };
    std::string result;
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '{') {
            const auto end = text.find('}', i + 1);
            if (end != std::string_view::npos) {
                if (const auto replaced = value(text.substr(i + 1, end - i - 1)); !replaced.empty()) {
                    result += replaced;
                    i = end + 1;
                    continue;
                }
            }
        }
        result += text[i++]; // An unknown variable is left as written.
    }
    return result;
}

// Removes '<' and '>', and cuts by characters without splitting UTF-8.
inline std::string youtubeText(std::string_view text, std::size_t maximum, bool singleLine) {
    std::string result;
    std::size_t characters = 0;
    for (const char c : text) {
        if (c == '<' || c == '>' || c == '\r') continue;
        const bool continuation = (static_cast<unsigned char>(c) & 0xC0) == 0x80;
        if (!continuation && ++characters > maximum) break;
        result += singleLine && (c == '\n' || c == '\t') ? ' ' : c;
    }
    return result;
}

inline std::string broadcastTitle(std::string_view pattern, const Moment& m, int session) {
    auto title = youtubeText(expand(pattern, m, session), 100, true);
    // YouTube requires a title.
    return title.find_first_not_of(' ') == std::string::npos ? "Beat Saber" : title;
}

inline std::string broadcastDescription(std::string_view pattern, const Moment& m, int session) {
    return youtubeText(expand(pattern, m, session), 5000, false);
}

inline std::string elapsed(int seconds) {
    char text[16];
    if (seconds >= 3600) std::snprintf(text, sizeof text, "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else std::snprintf(text, sizeof text, "%d:%02d", seconds / 60, seconds % 60);
    return text;
}

}
