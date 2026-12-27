#pragma once
// Settings (JSON visible in ModData) and secrets (JSON in the game's private folder).
#include "youtube.hpp"
#include "rapidjson/prettywriter.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <type_traits>

namespace broadcast::storage {

inline std::string readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
// Written aside and renamed: an interruption does not leave the file half written.
inline bool writeFile(const std::string& path, std::string_view text) {
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    { std::ofstream file(path + ".tmp", std::ios::binary); file << text; if (!file.flush()) return false; }
    std::filesystem::rename(path + ".tmp", path, error);
    return !error;
}

constexpr std::array<const char*, 2> destinations{"youtube", "rtmp"};
constexpr std::array<const char*, 3> privacies{"private", "unlisted", "public"};
constexpr std::array<const char*, 4> presets{"light", "balanced", "quality", "custom"};
constexpr std::array<const char*, 3> cameras{"headset", "smooth", "fixed"};
constexpr std::array<const char*, 4> codecs{"auto", "h264", "hevc", "av1"};

// Walks all the settings once; works for both reading and saving.
template <class Visitor>
void visit(Settings& s, Visitor&& field) {
    field("version", s.version);
    field("destination", s.destination, destinations);
    field("autoStart", s.autoStart);
    field("countdownSeconds", s.countdownSeconds);
    field("privacy", s.privacy, privacies);
    field("title", s.title);
    field("description", s.description);
    field("preset", s.video.preset, presets);
    field("codec", s.video.codec, codecs);
    field("height", s.video.height);
    field("fps", s.video.fps);
    field("kbps", s.video.kbps);
    field("keyframeSeconds", s.video.keyframeSeconds);
    field("constantBitrate", s.video.constantBitrate);
    field("realtime", s.video.realtime);
    field("fov", s.video.fov);
    field("tilt", s.video.tilt);
    field("steady", s.video.steady);
    field("steadyLevel", s.video.steadyLevel);
    field("audioKbps", s.audioKbps);
    field("adaptiveBitrate", s.adaptiveBitrate);
    field("session", s.session);
    field("camera", s.camera.mode, cameras);
    field("cameraFov", s.camera.fov);
    field("cameraOffsetX", s.camera.offsetX);
    field("cameraOffsetY", s.camera.offsetY);
    field("cameraOffsetZ", s.camera.offsetZ);
    field("cameraSmoothing", s.camera.smoothing);
    field("cameraMoveSmoothing", s.camera.moveSmoothing);
    field("cameraTilt", s.camera.tilt);
    field("cameraLevel", s.camera.level);
    field("cameraLookAtMe", s.camera.lookAtMe);
    field("cameraX", s.camera.x);
    field("cameraY", s.camera.y);
    field("cameraZ", s.camera.z);
    field("cameraPitch", s.camera.pitch);
    field("cameraYaw", s.camera.yaw);
    field("cameraRoll", s.camera.roll);
    field("cameraInGame", s.camera.inGame);
    field("cameraHidePanels", s.camera.hidePanels);
    field("chat", s.chat.enabled);
    field("chatChannel", s.chat.channel);
    field("chatInMenu", s.chat.inMenu);
    field("chatInGame", s.chat.inGame);
    const auto place = [&](const std::string& name, Place& value) {
        field((name + "X").c_str(), value.x);
        field((name + "Y").c_str(), value.y);
        field((name + "Z").c_str(), value.z);
        field((name + "Width").c_str(), value.width);
    };
    place("chatMenu", s.chat.menu);
    place("chatGame", s.chat.game);
    field("chatHeight", s.chat.height);
    field("chatOpacity", s.chat.opacity);
    field("chatTextScale", s.chat.textScale);
    field("chatHideCommands", s.chat.hideCommands);
    field("microphoneOpen", s.voice.openMicrophone);
    field("microphoneGain", s.voice.gain);
    field("gameVolume", s.voice.game);
    field("duckGame", s.voice.duck);
    field("duckAmount", s.voice.duckAmount);
    field("speech", s.speech.enabled);
    field("speechNames", s.speech.names);
    field("speechOnlySpecial", s.speech.onlySpecial);
    field("speechInGame", s.speech.inGame);
    field("speechInStream", s.speech.inStream);
    field("speechVolume", s.speech.volume);
    field("speechRate", s.speech.rate);
    field("speechLanguage", s.speech.language);
    field("requests", s.requests.enabled);
    field("requestsOpen", s.requests.open);
    field("requestsPerUser", s.requests.perUser);
    field("requestsMaximum", s.requests.maxQueue);
    field("requestsMaxMinutes", s.requests.maxMinutes);
    field("requestsMinScore", s.requests.minScore);
    field("requestsMaxNps", s.requests.maxNps);
    place("requestsBoard", s.requests.board);
    field("quickPanel", s.quick.enabled);
    field("quickUnlockSeconds", s.quick.unlockSeconds);
    place("quick", s.quick.place);
}

// false: the file exists but cannot be parsed. Whatever was in `settings` is left alone.
inline bool parse(const std::string& text, Settings& settings) {
    rapidjson::Document document;
    document.Parse<rapidjson::kParseCommentsFlag | rapidjson::kParseTrailingCommasFlag>(text.c_str(), text.size());
    if (document.HasParseError() || !document.IsObject()) return false;
    settings.version = 1; // The first version did not record it.
    visit(settings, [&](const char* name, auto& value, const auto&... names) {
        const auto found = document.FindMember(name);
        if (found == document.MemberEnd()) return;
        const auto& json = found->value;
        using T = std::remove_reference_t<decltype(value)>;
        if constexpr (std::is_enum_v<T>) {
            const auto choose = [&](const auto& list) { for (std::size_t i = 0; i < list.size(); ++i) if (json.IsString() && json.GetString() == std::string_view(list[i])) value = static_cast<T>(i); };
            (choose(names), ...);
        } else if constexpr (std::is_same_v<T, bool>) { if (json.IsBool()) value = json.GetBool(); }
        else if constexpr (std::is_same_v<T, int>) { if (json.IsInt()) value = json.GetInt(); }
        else if constexpr (std::is_same_v<T, float>) { if (json.IsNumber()) value = json.GetFloat(); }
        else if (json.IsString()) value.assign(json.GetString(), json.GetStringLength());
    });
    settings.sanitize();
    settings.upgrade();
    return true;
}

inline std::string serialize(Settings settings) {
    rapidjson::StringBuffer buffer;
    rapidjson::PrettyWriter writer(buffer);
    writer.StartObject();
    visit(settings, [&](const char* name, auto& value, const auto&... names) {
        writer.Key(name);
        using T = std::remove_reference_t<decltype(value)>;
        if constexpr (std::is_enum_v<T>) (writer.String(names[static_cast<std::size_t>(value)]), ...);
        else if constexpr (std::is_same_v<T, bool>) writer.Bool(value);
        else if constexpr (std::is_same_v<T, int>) writer.Int(value);
        else if constexpr (std::is_same_v<T, float>) writer.Double(value);
        else writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
    });
    writer.EndObject();
    return buffer.GetString();
}

struct Secrets {
    youtube::Account account;
    std::string url, key; // RTMP destination.
};

namespace detail {
template <class Visitor> void visit(Secrets& s, Visitor&& field) {
    field("clientId", s.account.clientId);
    field("clientSecret", s.account.clientSecret);
    field("refreshToken", s.account.refreshToken);
    field("streamId", s.account.streamId);
    field("server", s.account.server);
    field("url", s.url);
    field("key", s.key);
}
inline std::string trim(std::string text) {
    const auto begin = text.find_first_not_of(" \t\r\n"), end = text.find_last_not_of(" \t\r\n");
    return begin == std::string::npos ? std::string() : text.substr(begin, end - begin + 1);
}
}

inline void parse(const std::string& text, Secrets& secrets) {
    rapidjson::Document document;
    document.Parse(text.c_str(), text.size());
    if (document.HasParseError() || !document.IsObject()) return;
    detail::visit(secrets, [&](const char* name, std::string& value) { value = youtube::detail::text(document, {name}); });
}
inline std::string serialize(Secrets secrets) {
    rapidjson::StringBuffer buffer;
    rapidjson::Writer writer(buffer);
    writer.StartObject();
    detail::visit(secrets, [&](const char* name, std::string& value) { writer.Key(name); writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size())); });
    writer.EndObject();
    return buffer.GetString();
}

// File left by the user: the JSON that Google Cloud downloads, {"url","key","channel"} or just
// {"channel"}, or a text file
// with only the YouTube stream key. Returns what was imported; empty if nothing.
inline std::string import(const std::string& content, Secrets& secrets, Settings& settings) {
    const auto text = detail::trim(content.starts_with("\xEF\xBB\xBF") ? content.substr(3) : content);
    if (text.empty()) return {};
    if (text[0] != '{') {
        if (text.find_first_of(" \t\r\n") != std::string::npos) return {};
        secrets.url = "rtmps://a.rtmps.youtube.com/live2";
        secrets.key = text;
        settings.destination = Destination::Rtmp;
        return "YouTube stream key";
    }
    rapidjson::Document document;
    document.Parse(text.c_str(), text.size());
    if (document.HasParseError()) return {};
    for (const char* section : {"installed", "web"}) {
        const auto id = youtube::detail::text(document, {section, "client_id"}), secret = youtube::detail::text(document, {section, "client_secret"});
        if (id.empty() || secret.empty()) continue;
        if (id != secrets.account.clientId) secrets.account = {id, secret, {}, {}, {}};
        settings.destination = Destination::YouTube;
        return "Google credentials";
    }
    const auto url = youtube::detail::text(document, {"url"}), key = youtube::detail::text(document, {"key"});
    const auto channel = youtube::detail::text(document, {"channel"});
    const bool onlyChannel = !channel.empty() && url.empty() && key.empty();
    if (!onlyChannel && !rtmpProblem(url, key).empty()) return {};
    if (!channel.empty()) settings.chat.channel = channel;
    if (onlyChannel) return "chat channel";
    secrets.url = url;
    secrets.key = key;
    settings.destination = Destination::Rtmp;
    return "RTMP server and key";
}

}
