#pragma once
// Maps that viewers ask for with "!bsr <code>" and the list the streamer manages.
// No Unity, Android or network: covered by the PC tests.
#include "chat.hpp"
#include "settings.hpp"
#include "rapidjson/prettywriter.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace broadcast::requests {

struct Song {
    std::string key, name, mapper, hash, cover, download;
    int seconds = 0;
    float nps = 0, score = 0; // Notes per second of the densest difficulty; rating from 0 to 1.
};

struct Command {
    enum class Type { Request, Cancel, Open, Close } type;
    std::string key;
};

inline std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Accepts the bare code or the BeatSaver link.
inline std::string parseKey(std::string_view text) {
    if (const auto at = text.rfind("/maps/"); at != std::string_view::npos) text = text.substr(at + 6);
    if (text.starts_with("!")) text = text.substr(1);
    const auto key = lower(text.substr(0, text.find_first_of("/?# ")));
    const bool valid = !key.empty() && key.size() <= 8 && std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isxdigit(c); });
    return valid ? key : std::string();
}

inline std::optional<Command> parseCommand(std::string_view text) {
    std::vector<std::string_view> words;
    for (std::size_t at = 0; at < text.size();) {
        const auto begin = text.find_first_not_of(" \t\n", at);
        if (begin == std::string_view::npos) break;
        at = std::min(text.find_first_of(" \t\n", begin), text.size());
        words.push_back(text.substr(begin, at - begin));
    }
    if (words.empty() || words[0][0] != '!') return std::nullopt;
    const auto name = lower(words[0].substr(1));
    if (name == "bsr" || name == "sr" || name == "request") {
        const auto key = words.size() > 1 ? parseKey(words[1]) : std::string();
        return key.empty() ? std::nullopt : std::optional(Command{Command::Type::Request, key});
    }
    if (name == "oops" || name == "wrongsong") return Command{Command::Type::Cancel, {}};
    if (name == "open") return Command{Command::Type::Open, {}};
    if (name == "close") return Command{Command::Type::Close, {}};
    return std::nullopt;
}

// Response of api.beatsaver.com/maps/id/<code>.
inline std::optional<Song> parseSong(const std::string& json) {
    using youtube::detail::get;
    using youtube::detail::text;
    rapidjson::Document document;
    document.Parse(json.c_str(), json.size());
    if (document.HasParseError() || !document.IsObject()) return std::nullopt;
    const auto* versions = get(document, {"versions"});
    if (!versions || !versions->IsArray() || versions->Empty()) return std::nullopt;
    const rapidjson::Value* version = &(*versions)[0];
    for (const auto& item : versions->GetArray()) if (text(item, {"state"}) == "Published") version = &item;
    Song song{text(document, {"id"}), text(document, {"metadata", "songName"}), text(document, {"metadata", "levelAuthorName"}), lower(text(*version, {"hash"})),
        text(*version, {"coverURL"}), text(*version, {"downloadURL"}), youtube::detail::integer(document, {"metadata", "duration"}, 0)};
    if (song.name.empty()) song.name = text(document, {"name"});
    if (song.mapper.empty()) song.mapper = text(document, {"uploader", "name"});
    if (const auto* score = get(document, {"stats", "score"}); score && score->IsNumber()) song.score = score->GetFloat();
    if (const auto* diffs = get(*version, {"diffs"}); diffs && diffs->IsArray())
        for (const auto& diff : diffs->GetArray()) if (const auto* nps = get(diff, {"nps"}); nps && nps->IsNumber()) song.nps = std::max(song.nps, nps->GetFloat());
    const bool safe = parseKey(song.key) == song.key && song.hash.size() == 40 && song.hash.find_first_not_of("0123456789abcdef") == std::string::npos && song.download.starts_with("https://");
    return safe ? std::optional(song) : std::nullopt;
}

// Folder name without characters that break paths, like the ones other managers use.
inline std::string folderName(const Song& song) {
    std::string name;
    for (const char c : song.name + " - " + song.mapper) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 32 && byte < 127 && std::string_view("<>:\"/\\|?*").find(c) == std::string_view::npos) name += c;
    }
    name = name.substr(0, 80);
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    return song.key + " (" + name + ")";
}

enum class State { Waiting, Downloading, Ready, Failed };
struct Request {
    Song song;
    std::string user, userId, problem;
    State state = State::Waiting;
    bool saved = false; // Saved for another day: it leaves the queue, but is not lost.
    float progress = 0;
    bool open() const { return !saved; }
};

// Why a map is not accepted, in words; empty if it is.
inline std::string rejection(const Song& song, const RequestSettings& limits) {
    if (limits.maxMinutes > 0 && song.seconds > limits.maxMinutes * 60) return "it is too long";
    if (limits.maxNps > 0 && song.nps > limits.maxNps) return "it is too fast";
    if (limits.minScore > 0 && song.score * 100 < static_cast<float>(limits.minScore)) return "it is poorly rated";
    return {};
}

class Queue {
public:
    std::vector<Request> items;
    std::set<std::string> blockedUsers, blockedMaps;

    Request* find(std::string_view key) {
        const auto found = std::find_if(items.begin(), items.end(), [&](const auto& item) { return item.song.key == key; });
        return found == items.end() ? nullptr : &*found;
    }
    int waiting() const { return static_cast<int>(std::count_if(items.begin(), items.end(), [](const auto& item) { return item.open(); })); }

    // Before asking BeatSaver.
    std::string check(const std::string& key, const std::string& userId, const RequestSettings& limits) {
        if (blockedUsers.contains(userId)) return "that user is banned";
        if (blockedMaps.contains(key)) return "that map is banned";
        if (find(key)) return "it is already in the list";
        if (waiting() >= limits.maxQueue) return "the list is full";
        const auto own = std::count_if(items.begin(), items.end(), [&](const auto& item) { return item.open() && item.userId == userId; });
        return own >= limits.perUser ? "you have already requested " + std::to_string(own) : std::string();
    }
    // Removes someone's last request, unless it is being downloaded.
    std::string cancel(const std::string& userId) {
        for (auto item = items.rbegin(); item != items.rend(); ++item) {
            if (item->userId != userId || !item->open() || item->state == State::Downloading) continue;
            const auto name = item->song.name;
            items.erase(std::next(item).base());
            return name;
        }
        return {};
    }
    void remove(const std::string& key) { std::erase_if(items, [&](const auto& item) { return item.song.key == key; }); }
    void blockUser(const std::string& userId) {
        if (userId.empty()) return;
        blockedUsers.insert(userId);
        std::erase_if(items, [&](const auto& item) { return item.userId == userId && item.open() && item.state != State::Downloading; });
    }

    std::string serialize() const {
        rapidjson::StringBuffer buffer;
        rapidjson::PrettyWriter writer(buffer);
        const auto string = [&](const char* key, const std::string& value) { writer.Key(key); writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size())); };
        const auto list = [&](const char* key, const std::set<std::string>& values) { writer.Key(key); writer.StartArray(); for (const auto& value : values) writer.String(value.c_str()); writer.EndArray(); };
        writer.StartObject();
        writer.Key("requests"); writer.StartArray();
        for (const auto& item : items) {
            writer.StartObject();
            string("key", item.song.key); string("name", item.song.name); string("mapper", item.song.mapper); string("hash", item.song.hash);
            string("cover", item.song.cover); string("download", item.song.download); string("user", item.user); string("userId", item.userId);
            writer.Key("seconds"); writer.Int(item.song.seconds);
            writer.Key("nps"); writer.Double(item.song.nps);
            writer.Key("score"); writer.Double(item.song.score);
            writer.Key("ready"); writer.Bool(item.state == State::Ready);
            writer.Key("saved"); writer.Bool(item.saved);
            writer.EndObject();
        }
        writer.EndArray();
        list("blockedUsers", blockedUsers);
        list("blockedMaps", blockedMaps);
        writer.EndObject();
        return buffer.GetString();
    }
    void parse(const std::string& json) {
        using youtube::detail::get;
        using youtube::detail::text;
        rapidjson::Document document;
        document.Parse(json.c_str(), json.size());
        if (document.HasParseError() || !document.IsObject()) return;
        const auto number = [](const rapidjson::Value& from, const char* name) { const auto* found = get(from, {name}); return found && found->IsNumber() ? found->GetFloat() : 0; };
        const auto boolean = [](const rapidjson::Value& from, const char* name) { const auto* found = get(from, {name}); return found && found->IsBool() && found->GetBool(); };
        if (const auto* list = get(document, {"requests"}); list && list->IsArray()) for (const auto& item : list->GetArray()) {
            Request request;
            request.song = {text(item, {"key"}), text(item, {"name"}), text(item, {"mapper"}), text(item, {"hash"}), text(item, {"cover"}), text(item, {"download"}),
                static_cast<int>(number(item, "seconds")), number(item, "nps"), number(item, "score")};
            request.user = text(item, {"user"});
            request.userId = text(item, {"userId"});
            request.state = boolean(item, "ready") ? State::Ready : State::Waiting; // A half-done download is repeated.
            request.saved = boolean(item, "saved");
            if (!parseKey(request.song.key).empty() && !find(request.song.key)) items.push_back(std::move(request));
        }
        for (auto [name, set] : {std::pair{"blockedUsers", &blockedUsers}, std::pair{"blockedMaps", &blockedMaps}})
            if (const auto* list = get(document, {name}); list && list->IsArray()) for (const auto& item : list->GetArray()) if (item.IsString()) set->insert(item.GetString());
    }
};

}
