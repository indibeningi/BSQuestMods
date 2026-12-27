#pragma once
#include <array>
#include <optional>
#include <string_view>

namespace SongCore::Utils {
// Finds "version" or "_version" : "M.m[.b]" (one build digit) and returns the
// three numbers, with -1 for a missing build like System.Version.
inline std::optional<std::array<int, 3>> ParseVersionText(std::string_view text) {
    auto space = [](char c) { return c == ' ' || (c >= '\t' && c <= '\r'); };
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    for (size_t key = text.find("version\""); key != std::string_view::npos; key = text.find("version\"", key + 1)) {
        if (!key || (text[key - 1] != '"' && !(text[key - 1] == '_' && key >= 2 && text[key - 2] == '"'))) continue;
        size_t at = key + 8;
        auto skip = [&] { while (at < text.size() && space(text[at])) ++at; };
        auto take = [&](char c) { if (at >= text.size() || text[at] != c) return false; ++at; return true; };
        auto number = [&](int& value) {
            const auto start = at;
            long long total = 0;
            while (at < text.size() && digit(text[at])) {
                total = total * 10 + (text[at++] - '0');
                if (total > 2147483647) total = 2147483648LL;
            }
            value = static_cast<int>(total > 2147483647 ? -1 : total);
            return at != start;
        };
        std::array<int, 3> parts{0, 0, -1};
        skip(); if (!take(':')) continue;
        skip(); if (!take('"') || !number(parts[0]) || !take('.') || !number(parts[1])) continue;
        const bool separator = take('.');
        const bool build = at < text.size() && digit(text[at]);
        if (build) parts[2] = text[at++] - '0';
        if (!take('"')) continue;
        // The first well-formed field decides, even if System.Version rejects it.
        if (parts[0] < 0 || parts[1] < 0 || (separator != build)) return std::nullopt;
        return parts;
    }
    return std::nullopt;
}
}
