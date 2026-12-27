#pragma once
// Decisions of the update notice, without Unity or Android so PC tests cover them.
#include <algorithm>
#include <cstddef>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace bsqm::policy {

struct Installed { std::string id, name, version, game; };
struct Release { std::string id, game, version; };
struct Update { std::string id, name, current, latest; };
struct State {
    std::string acknowledged;                   // day OK was pressed, YYYY-MM-DD
    std::map<std::string, std::string> skipped; // mod id -> silenced version
};

constexpr std::size_t maximumManifestBytes = 16 * 1024;

inline bool only(std::string_view value, std::string_view allowed, std::size_t maximum) {
    return !value.empty() && value.size() <= maximum && value.find_first_not_of(allowed) == std::string_view::npos;
}
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline bool validId(std::string_view id) { return only(id, "abcdefghijklmnopqrstuvwxyz0123456789-", 64); }
inline bool validGame(std::string_view game) { return only(game, "0123456789.", 16); }
// Versions are the only remote text shown in game, hence the narrow alphabet.
inline bool validVersion(std::string_view version) {
    return only(version, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.+-", 32) && digit(version.front());
}

inline std::vector<std::string> split(std::string_view text, char separator) {
    std::vector<std::string> parts;
    for (std::size_t start = 0;;) {
        const auto end = text.find(separator, start);
        parts.emplace_back(text.substr(start, end == std::string_view::npos ? end : end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}

inline bool numeric(const std::string& part) { return !part.empty() && std::all_of(part.begin(), part.end(), digit); }
inline int compareNumbers(std::string a, std::string b) {
    a.erase(0, std::min(a.find_first_not_of('0'), a.size()));
    b.erase(0, std::min(b.find_first_not_of('0'), b.size()));
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return a == b ? 0 : (a < b ? -1 : 1);
}
inline int compareParts(const std::string& a, const std::string& b) {
    if (numeric(a) && numeric(b)) return compareNumbers(a, b);
    if (numeric(a) != numeric(b)) return numeric(a) ? -1 : 1;
    return a == b ? 0 : (a < b ? -1 : 1);
}

// Semantic version order: 1.2.0-dev.9 < 1.2.0-dev.11 < 1.2.0 < 1.10.0.
inline int compareVersions(const std::string& a, const std::string& b) {
    const auto parse = [](const std::string& text) {
        const auto clean = text.substr(0, text.find('+'));
        const auto dash = clean.find('-');
        return std::pair{split(clean.substr(0, dash), '.'),
                         dash == std::string::npos ? std::vector<std::string>{} : split(clean.substr(dash + 1), '.')};
    };
    const auto [left, leftPre] = parse(a);
    const auto [right, rightPre] = parse(b);
    for (std::size_t i = 0; i < std::max(left.size(), right.size()); ++i)
        if (const int order = compareParts(i < left.size() ? left[i] : "0", i < right.size() ? right[i] : "0")) return order;
    if (leftPre.empty() || rightPre.empty()) return leftPre.empty() == rightPre.empty() ? 0 : (leftPre.empty() ? 1 : -1);
    for (std::size_t i = 0; i < std::min(leftPre.size(), rightPre.size()); ++i)
        if (const int order = compareParts(leftPre[i], rightPre[i])) return order;
    return leftPre.size() == rightPre.size() ? 0 : (leftPre.size() < rightPre.size() ? -1 : 1);
}

inline std::vector<std::vector<std::string>> words(std::string_view text) {
    std::vector<std::vector<std::string>> lines;
    std::istringstream input{std::string(text)};
    for (std::string line; std::getline(input, line);) {
        std::istringstream row(line);
        std::vector<std::string> fields;
        for (std::string field; row >> field;) fields.push_back(std::move(field));
        if (!fields.empty() && fields.front().front() != '#') lines.push_back(std::move(fields));
    }
    return lines;
}

// One release per line: <mod-id> <game-version> <latest-version>. Anything else is ignored.
inline std::vector<Release> parseManifest(std::string_view text) {
    std::vector<Release> releases;
    if (text.size() > maximumManifestBytes) return releases;
    for (const auto& row : words(text))
        if (row.size() == 3 && validId(row[0]) && validGame(row[1]) && validVersion(row[2]))
            releases.push_back({row[0], row[1], row[2]});
    return releases;
}

inline State parseState(std::string_view text) {
    State state;
    for (const auto& row : words(text)) {
        if (row.size() == 2 && row[0] == "acknowledged") state.acknowledged = row[1];
        else if (row.size() == 3 && row[0] == "skip" && validId(row[1]) && validVersion(row[2])) state.skipped[row[1]] = row[2];
    }
    return state;
}

inline std::string serialize(const State& state) {
    std::string text;
    if (!state.acknowledged.empty()) text += "acknowledged " + state.acknowledged + "\n";
    for (const auto& [id, version] : state.skipped) text += "skip " + id + " " + version + "\n";
    return text;
}

// What deserves a notice today. Empty after OK until the date changes.
inline std::vector<Update> pending(const std::vector<Installed>& installed, const std::vector<Release>& releases,
                                   const State& state, const std::string& today) {
    std::vector<Update> updates;
    if (!today.empty() && state.acknowledged == today) return updates;
    for (const auto& mod : installed) {
        std::string latest;
        for (const auto& release : releases)
            if (release.id == mod.id && release.game == mod.game && compareVersions(release.version, mod.version) > 0 &&
                (latest.empty() || compareVersions(release.version, latest) > 0))
                latest = release.version;
        if (latest.empty()) continue;
        const auto skipped = state.skipped.find(mod.id);
        if (skipped != state.skipped.end() && compareVersions(latest, skipped->second) <= 0) continue;
        updates.push_back({mod.id, mod.name, mod.version, latest});
    }
    return updates;
}

// Registry shared by the mods of one game process: one tab-separated line each.
inline std::vector<Installed> parseRegistry(std::string_view text) {
    std::vector<Installed> mods;
    for (const auto& line : split(text, '\n')) {
        const auto row = split(line, '\t');
        if (row.size() == 4 && validId(row[0]) && validVersion(row[2]) && validGame(row[3]))
            mods.push_back({row[0], row[1], row[2], row[3]});
    }
    return mods;
}
}
