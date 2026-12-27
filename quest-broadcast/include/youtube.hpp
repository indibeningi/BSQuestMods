#pragma once
// YouTube API for live streams and its sign-in with a code. It opens no connections:
// it receives a function that makes the request, so it is tested on PC with fake responses.
#include "settings.hpp"
#include "templates.hpp"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace broadcast::youtube {

struct Request {
    std::string method, url, body{}, contentType{}, token{}; // `token` goes in the Authorization header.
    std::string agent{}; // User-Agent; empty: the system one.
};
struct Response {
    int status = 0; // 0: there was no connection.
    std::string body;
};
using Http = std::function<Response(const Request&)>;

// What is kept in the game's private folder. Never logged or shown.
// With your own Google project it talks to Google. Without one, to the sign-in server
// (server/), which adds the client id and secret; its address is saved when signing in.
struct Account {
    std::string clientId, clientSecret, refreshToken, streamId, server;
    bool ownProject() const { return !clientId.empty() && !clientSecret.empty(); }
    bool signedIn() const { return !refreshToken.empty() && (ownProject() || !server.empty()); }
};

struct Ingest { std::string url, key, broadcastId; };

struct Login {
    std::string deviceCode, userCode, page;
    int interval = 5, seconds = 1800;
};
enum class LoginStep { Waiting, SlowDown, Done, Failed };

namespace detail {

using Json = rapidjson::Value;

inline const Json* get(const Json& value, std::initializer_list<const char*> path) {
    const Json* at = &value;
    for (const char* name : path) {
        if (!at->IsObject()) return nullptr;
        const auto found = at->FindMember(name);
        if (found == at->MemberEnd()) return nullptr;
        at = &found->value;
    }
    return at;
}
inline std::string text(const Json& value, std::initializer_list<const char*> path) {
    const auto* found = get(value, path);
    return found && found->IsString() ? std::string(found->GetString(), found->GetStringLength()) : std::string();
}
inline int integer(const Json& value, std::initializer_list<const char*> path, int fallback) {
    const auto* found = get(value, path);
    return found && found->IsInt() ? found->GetInt() : fallback;
}
inline const Json* first(const Json& value) {
    const auto* items = get(value, {"items"});
    return items && items->IsArray() && !items->Empty() ? &(*items)[0] : nullptr;
}

inline std::string percent(std::string_view text) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if ((byte >= '0' && byte <= '9') || (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') || c == '-' || c == '_' || c == '.' || c == '~') out += c;
        else { out += '%'; out += digits[byte >> 4]; out += digits[byte & 15]; }
    }
    return out;
}
inline std::string form(std::initializer_list<std::pair<const char*, std::string_view>> fields) {
    std::string out;
    for (const auto& [name, value] : fields) out += (out.empty() ? "" : "&") + std::string(name) + "=" + percent(value);
    return out;
}

// First meaningful line of the published file. https only: sessions travel to that address.
inline std::string serverAddress(std::string_view body) {
    while (!body.empty()) {
        const auto end = body.find('\n');
        auto line = body.substr(0, end);
        body.remove_prefix(end == std::string_view::npos ? body.size() : end + 1);
        while (!line.empty() && static_cast<unsigned char>(line.back()) <= ' ') line.remove_suffix(1);
        while (!line.empty() && static_cast<unsigned char>(line.front()) <= ' ') line.remove_prefix(1);
        if (line.empty() || line.front() == '#') continue;
        if (!line.starts_with("https://") || line.size() < 12 || line.size() > 200 || line.find_first_of(" \t\"<>\\?#@") != std::string_view::npos) return {};
        std::string address(line);
        if (address.back() != '/') address += '/';
        return address;
    }
    return {};
}

}

class Client {
    static constexpr const char* api = "https://www.googleapis.com/youtube/v3/";
    static constexpr const char* gaming = "20"; // "Gaming". The API does not let you pick the specific game.
    static constexpr const char* google = "https://oauth2.googleapis.com/";
    // Where the sign-in server is. Moving it does not require a new version of the mod.
    static constexpr const char* directory = "https://indibeningi.github.io/BSQuestMods/quest-broadcast/login-server.txt";

    Http http_;
    Account& account_;
    std::string access_, error_;

    bool parse(const Response& response, rapidjson::Document& document) {
        document.Parse(response.body.c_str(), response.body.size());
        if (document.HasParseError() || !document.IsObject()) document.SetObject();
        if (response.status >= 200 && response.status < 300) return true;
        if (response.status == 0) { error_ = "No connection to Google"; return false; }
        const auto* reasons = detail::get(document, {"error", "errors"});
        std::string reason = reasons && reasons->IsArray() && !reasons->Empty() ? detail::text((*reasons)[0], {"reason"}) : detail::text(document, {"error"});
        error_ = explain(reason, account_.ownProject()) + " (" + (reason.empty() ? "" : reason + ", ") + std::to_string(response.status) + ")";
        return false;
    }

    static std::string explain(std::string_view reason, bool ownProject) {
        if (reason == "liveStreamingNotEnabled") return "Your channel does not have live streaming turned on. Turn it on in YouTube Studio; it takes up to 24 hours";
        if (reason == "invalid_grant") return "Your Google session has expired: sign in again";
        if (reason == "invalid_client") return ownProject ? "Google does not recognise the project: check the imported credentials" : "The sign-in server is misconfigured";
        if (reason == "rate_limit_exceeded") return "Too many attempts: wait a minute";
        if (reason == "temporarily_unavailable") return "The sign-in server cannot reach Google";
        if (reason == "quotaExceeded" || reason == "dailyLimitExceeded") return "The daily quota of the Google project is used up";
        if (reason == "accessNotConfigured") return "YouTube Data API v3 is not enabled in your Google project";
        if (reason == "userRequestsExceedRateLimit" || reason == "rateLimitExceeded") return "Too many requests to YouTube in a row";
        return "YouTube rejected the request";
    }

    // Sign-in request. Your own credentials only go to Google.
    Response authorize(const char* path, std::string body) {
        const bool own = account_.ownProject();
        if (own) {
            auto client = detail::form({{"client_id", account_.clientId}});
            if (std::string_view(path) == "token") client += "&" + detail::form({{"client_secret", account_.clientSecret}});
            body = client + "&" + body;
        }
        return http_({"POST", (own ? std::string(google) : account_.server) + path, body, "application/x-www-form-urlencoded", {}});
    }
    bool post(const char* path, const std::string& body, rapidjson::Document& reply) {
        const auto response = authorize(path, body);
        if (parse(response, reply)) return true;
        // A proxy that is down in front of the server answers with a page, not with Google's error.
        if (!account_.ownProject() && (response.status == 0 || response.status >= 500)) error_ = "The sign-in server is not responding (" + std::to_string(response.status) + ")";
        return false;
    }
    // Without your own project: ask where the server is.
    bool locate() {
        const auto response = http_({"GET", directory});
        if (response.status == 0) { error_ = "No connection"; return false; }
        account_.server = response.status == 200 ? detail::serverAddress(response.body) : std::string();
        if (account_.server.empty()) error_ = "Signing in without your own Google project is not available yet";
        return !account_.server.empty();
    }
    bool call(const char* method, const std::string& path, const std::string& body, rapidjson::Document& reply) {
        return parse(http_({method, api + path, body, body.empty() ? "" : "application/json; charset=utf-8", access_}), reply);
    }

    bool refresh() {
        rapidjson::Document reply;
        if (!post("token", detail::form({{"refresh_token", account_.refreshToken}, {"grant_type", "refresh_token"}}), reply)) {
            if (error_.find("invalid_grant") != std::string::npos) account_.refreshToken.clear();
            return false;
        }
        access_ = detail::text(reply, {"access_token"});
        return !access_.empty();
    }

    // Ingest address and stream key. Created once and reused.
    std::optional<Ingest> stream() {
        rapidjson::Document reply;
        const rapidjson::Value* item = nullptr;
        if (!account_.streamId.empty()) {
            if (!call("GET", "liveStreams?part=cdn&id=" + detail::percent(account_.streamId), {}, reply)) return std::nullopt;
            item = detail::first(reply); // Empty if it was deleted from YouTube Studio.
        }
        if (!item) {
            if (!call("POST", "liveStreams?part=snippet,cdn,contentDetails",
                R"({"snippet":{"title":"Quest Broadcast"},"cdn":{"frameRate":"variable","ingestionType":"rtmp","resolution":"variable"},"contentDetails":{"isReusable":true}})", reply)) return std::nullopt;
            item = &reply;
            account_.streamId = detail::text(reply, {"id"});
        }
        Ingest ingest{detail::text(*item, {"cdn", "ingestionInfo", "rtmpsIngestionAddress"}), detail::text(*item, {"cdn", "ingestionInfo", "streamName"}), {}};
        if (!ingest.url.starts_with("rtmps://") || ingest.key.empty()) { error_ = "YouTube did not return an RTMPS address"; return std::nullopt; }
        return ingest;
    }


    // A broadcast of this mod that is still open: after a crash or a pause it is resumed.
    std::string unfinished() {
        for (const char* status : {"active", "upcoming"}) {
            rapidjson::Document reply;
            if (!call("GET", std::string("liveBroadcasts?part=id,contentDetails&maxResults=50&broadcastStatus=") + status, {}, reply)) return {};
            const auto* items = detail::get(reply, {"items"});
            if (!items || !items->IsArray()) continue;
            for (const auto& item : items->GetArray())
            {
                if (detail::text(item, {"contentDetails", "boundStreamId"}) != account_.streamId) continue;
                return detail::text(item, {"id"});
            }
        }
        return {};
    }

public:
    Client(Http http, Account& account) : http_(std::move(http)), account_(account) {}
    const std::string& error() const { return error_; } // Can be shown: it contains no keys.

    std::optional<Login> beginLogin() {
        rapidjson::Document reply;
        error_.clear();
        if (!account_.ownProject() && !locate()) return std::nullopt;
        if (!post("device/code", detail::form({{"scope", "https://www.googleapis.com/auth/youtube"}}), reply)) return std::nullopt;
        Login login{detail::text(reply, {"device_code"}), detail::text(reply, {"user_code"}), detail::text(reply, {"verification_url"}),
            detail::integer(reply, {"interval"}, 5), detail::integer(reply, {"expires_in"}, 1800)};
        if (login.deviceCode.empty() || login.userCode.empty()) { error_ = "Google did not return a code"; return std::nullopt; }
        return login;
    }
    LoginStep pollLogin(const Login& login) {
        const auto response = authorize("token", detail::form({{"device_code", login.deviceCode}, {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}}));
        // A dropout, or the server restarting, does not ruin the sign-in.
        if (response.status == 0 || response.status >= 500) return LoginStep::Waiting;
        if (response.status == 429) return LoginStep::SlowDown;
        rapidjson::Document reply;
        if (!parse(response, reply)) {
            const auto reason = detail::text(reply, {"error"});
            if (reason == "authorization_pending") return LoginStep::Waiting;
            if (reason == "slow_down") return LoginStep::SlowDown;
            if (reason == "access_denied") error_ = "You rejected the permission";
            if (reason == "expired_token") error_ = "The code has expired";
            return LoginStep::Failed;
        }
        account_.refreshToken = detail::text(reply, {"refresh_token"});
        return account_.refreshToken.empty() ? LoginStep::Failed : LoginStep::Done;
    }

    // Leaves a broadcast ready to receive video. YouTube puts it on air and ends it by itself.
    std::optional<Ingest> prepare(const Settings& settings, const std::string& title, const std::string& description, const std::string& startTime) {
        error_.clear();
        if (!account_.signedIn()) { error_ = "You need to sign in to YouTube"; return std::nullopt; }
        if (!refresh()) return std::nullopt;
        auto ingest = stream();
        if (!ingest) return std::nullopt;
        ingest->broadcastId = unfinished();
        if (!ingest->broadcastId.empty()) return ingest;
        error_.clear();

        rapidjson::StringBuffer buffer;
        rapidjson::Writer writer(buffer);
        const auto string = [&](const char* key, const std::string& value) { writer.Key(key); writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size())); };
        const auto boolean = [&](const char* key, bool value) { writer.Key(key); writer.Bool(value); };
        writer.StartObject();
        writer.Key("snippet"); writer.StartObject(); string("title", title); string("description", description); string("categoryId", gaming); string("scheduledStartTime", startTime); writer.EndObject();
        writer.Key("status"); writer.StartObject(); string("privacyStatus", apiName(settings.privacy)); boolean("selfDeclaredMadeForKids", false); writer.EndObject();
        writer.Key("contentDetails"); writer.StartObject(); boolean("enableAutoStart", true); boolean("enableAutoStop", true); string("latencyPreference", "ultraLow");
        writer.EndObject();
        writer.EndObject();
        rapidjson::Document reply;
        if (!call("POST", "liveBroadcasts?part=snippet,status,contentDetails", buffer.GetString(), reply)) return std::nullopt;
        ingest->broadcastId = detail::text(reply, {"id"});
        const auto privacy = detail::text(reply, {"status", "privacyStatus"});
        if (!call("POST", "liveBroadcasts/bind?part=id&id=" + detail::percent(ingest->broadcastId) + "&streamId=" + detail::percent(account_.streamId), {}, reply)) return std::nullopt;
        // It streams anyway, but the user has to know.
        if (privacy != apiName(settings.privacy)) error_ = "YouTube changed the visibility to \"" + privacy + "\"";
        return ingest;
    }
};

}
