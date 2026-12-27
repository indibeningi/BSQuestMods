#pragma once
// YouTube chat without signing in: the same thing the public chat page asks for.
// It is not a documented API: if YouTube changes something, the stream goes on and only the chat fails.
// It opens no connections, it receives a function that makes the request: it is tested on PC.
#include "youtube.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace broadcast::chat {

struct Run { std::string text, image; }; // With `image`, an emoji: `text` is its name.
enum class Kind { Text, Paid, Sticker, Member, Gift, Notice };

struct Message {
    Kind kind = Kind::Text;
    std::string id, author, authorId, photo;
    std::string badge; // Member badge: an image of each channel's own.
    bool owner = false, moderator = false, verified = false, member = false;
    std::vector<Run> runs, headline; // `headline`: "Welcome to...".
    std::string amount, picture; // Super Chat amount and the picture of the sticker or gift.
    std::uint32_t headerColor = 0, headerText = 0, bodyColor = 0, bodyText = 0; // ARGB, as YouTube sends them.
    std::int64_t us = 0;
    bool old = false; // It was already written when connecting: it is shown, but neither read aloud nor obeyed.

    std::string plain() const {
        std::string all;
        for (const auto& run : runs) if (run.image.empty()) all += run.text;
        return all;
    }
};

struct Event {
    enum class Type { Add, Remove, RemoveAuthor, Replace } type;
    Message message;
    std::string target; // Message or author it affects.
};

// What the user types to say which chat they want.
struct Source { std::string video, page; };
inline Source parseSource(std::string text) {
    const auto begin = text.find_first_not_of(" \t\r\n"), end = text.find_last_not_of(" \t\r\n");
    text = begin == std::string::npos ? "" : text.substr(begin, end - begin + 1);
    const auto clean = [](std::string_view part) {
        std::string out;
        for (const char c : part) {
            if (c == '/' || c == '?' || c == '&' || c == '#' || c == ' ') break;
            out += c;
        }
        return out;
    };
    for (const std::string_view mark : {"watch?v=", "&v=", "youtu.be/", "/live/", "live_chat?v=", "/video/"})
        if (const auto at = text.find(mark); at != std::string::npos)
            if (auto id = clean(std::string_view(text).substr(at + mark.size())); id.size() == 11) return {id, {}};
    std::string_view name = text;
    if (const auto at = name.find("youtube.com/"); at != std::string_view::npos) name = name.substr(at + 12);
    else if (name.find("://") != std::string_view::npos) return {};
    if (name.starts_with("channel/")) name = name.substr(8);
    const auto id = clean(name);
    if (id.empty() || id == "@") return {};
    if (id.starts_with("UC") && id.size() == 24) return {{}, "https://www.youtube.com/channel/" + id + "/live"};
    const std::string_view handle = std::string_view(id).substr(id[0] == '@');
    return {{}, "https://www.youtube.com/@" + youtube::detail::percent(handle) + "/live"};
}

inline constexpr const char* browser = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36";

namespace detail {

using youtube::detail::get;
using youtube::detail::text;
using Json = rapidjson::Value;

inline std::string absolute(std::string url) { return url.starts_with("//") ? "https:" + url : url; }
// The last thumbnail is the largest.
inline std::string picture(const Json* list) {
    return list && list->IsArray() && !list->Empty() ? absolute(text((*list)[list->Size() - 1], {"url"})) : std::string();
}
inline std::uint32_t color(const Json& value, const char* name) {
    const auto* found = get(value, {name});
    return found && found->IsUint() ? found->GetUint() : 0;
}
inline std::vector<Run> runs(const Json* value) {
    std::vector<Run> out;
    if (!value) return out;
    if (const auto simple = text(*value, {"simpleText"}); !simple.empty()) out.push_back({simple, {}});
    const auto* list = get(*value, {"runs"});
    if (!list || !list->IsArray()) return out;
    for (const auto& item : list->GetArray()) {
        if (const auto* emoji = get(item, {"emoji"})) {
            auto name = text(*emoji, {"image", "accessibility", "accessibilityData", "label"});
            out.push_back({name.empty() ? text(*emoji, {"emojiId"}) : name, picture(get(*emoji, {"image", "thumbnails"}))});
        } else out.push_back({text(item, {"text"}), {}});
    }
    return out;
}
inline void author(const Json& from, Message& message) {
    message.author = text(from, {"authorName", "simpleText"});
    message.photo = picture(get(from, {"authorPhoto", "thumbnails"}));
    const auto* badges = get(from, {"authorBadges"});
    if (!badges || !badges->IsArray()) return;
    for (const auto& item : badges->GetArray()) {
        const auto type = text(item, {"liveChatAuthorBadgeRenderer", "icon", "iconType"});
        message.owner |= type == "OWNER";
        message.moderator |= type == "MODERATOR";
        message.verified |= type == "VERIFIED";
        if (const auto custom = picture(get(item, {"liveChatAuthorBadgeRenderer", "customThumbnail", "thumbnails"})); !custom.empty()) { message.member = true; message.badge = custom; }
    }
}

inline std::optional<Message> message(const Json& item) {
    if (!item.IsObject() || item.MemberCount() == 0) return std::nullopt;
    const std::string_view type = item.MemberBegin()->name.GetString();
    const auto& body = item.MemberBegin()->value;
    Message out;
    out.id = text(body, {"id"});
    out.authorId = text(body, {"authorExternalChannelId"});
    if (const auto time = text(body, {"timestampUsec"}); !time.empty()) out.us = std::strtoll(time.c_str(), nullptr, 10);
    author(body, out);
    out.runs = runs(get(body, {"message"}));
    if (type == "liveChatTextMessageRenderer") return out;
    if (type == "liveChatPaidMessageRenderer") {
        out.kind = Kind::Paid;
        out.amount = text(body, {"purchaseAmountText", "simpleText"});
        out.headerColor = color(body, "headerBackgroundColor");
        out.headerText = color(body, "headerTextColor");
        out.bodyColor = color(body, "bodyBackgroundColor");
        out.bodyText = color(body, "bodyTextColor");
        return out;
    }
    if (type == "liveChatPaidStickerRenderer") {
        out.kind = Kind::Sticker;
        out.amount = text(body, {"purchaseAmountText", "simpleText"});
        out.picture = picture(get(body, {"sticker", "thumbnails"}));
        out.headerColor = out.bodyColor = color(body, "backgroundColor");
        out.headerText = out.bodyText = color(body, "moneyChipTextColor");
        return out;
    }
    if (type == "liveChatMembershipItemRenderer") {
        out.kind = Kind::Member;
        out.member = true;
        out.headline = runs(get(body, {"headerPrimaryText"}));
        if (out.headline.empty()) out.headline = runs(get(body, {"headerSubtext"}));
        return out;
    }
    if (type == "liveChatSponsorshipsGiftPurchaseAnnouncementRenderer") {
        const auto* header = get(body, {"header", "liveChatSponsorshipsHeaderRenderer"});
        if (!header) return std::nullopt;
        author(*header, out);
        out.kind = Kind::Member;
        out.headline = runs(get(*header, {"primaryText"}));
        return out;
    }
    if (type == "giftMessageViewModel") {
        out.kind = Kind::Gift;
        out.author = text(body, {"authorName", "content"});
        while (!out.author.empty() && out.author.back() == ' ') out.author.pop_back();
        out.photo = picture(get(body, {"authorAvatar", "avatarViewModel", "image", "sources"}));
        out.runs = {{text(body, {"text", "content"}), {}}};
        const auto* sources = get(body, {"giftImage", "sources"}); // The small one is enough.
        if (sources && sources->IsArray() && !sources->Empty()) out.picture = absolute(text((*sources)[0], {"url"}));
        return out;
    }
    if (type == "liveChatViewerEngagementMessageRenderer") { out.kind = Kind::Notice; return out; }
    return std::nullopt; // Placeholders, polls and whatever does not exist yet.
}

inline void actions(const Json* list, std::vector<Event>& out) {
    if (!list || !list->IsArray()) return;
    for (const auto& action : list->GetArray()) {
        if (const auto* item = get(action, {"addChatItemAction", "item"})) {
            if (auto parsed = message(*item)) out.push_back({Event::Type::Add, std::move(*parsed), {}});
        } else if (const auto* change = get(action, {"replaceChatItemAction"})) {
            const auto* other = get(*change, {"replacementItem"});
            if (auto parsed = other ? message(*other) : std::nullopt) out.push_back({Event::Type::Replace, std::move(*parsed), text(*change, {"targetItemId"})});
        } else if (auto id = text(action, {"removeChatItemAction", "targetItemId"}); !id.empty()) out.push_back({Event::Type::Remove, {}, id});
        else if (auto author = text(action, {"removeChatItemByAuthorAction", "externalChannelId"}); !author.empty()) out.push_back({Event::Type::RemoveAuthor, {}, author});
    }
}

// JSON object starting at `from`, counting braces outside the strings.
inline std::string_view object(std::string_view page, std::size_t from) {
    int depth = 0;
    bool quoted = false;
    for (std::size_t i = from; i < page.size(); ++i) {
        const char c = page[i];
        if (quoted) { if (c == '\\') ++i; else if (c == '"') quoted = false; }
        else if (c == '"') quoted = true;
        else if (c == '{') ++depth;
        else if (c == '}' && --depth == 0) return page.substr(from, i - from + 1);
    }
    return {};
}
inline std::string between(std::string_view page, std::string_view mark) {
    const auto at = page.find(mark);
    if (at == std::string_view::npos) return {};
    const auto begin = at + mark.size(), end = page.find('"', begin);
    return end == std::string_view::npos ? std::string() : std::string(page.substr(begin, end - begin));
}

}

class Client {
    // With another browser, YouTube answers with a page without data.

    youtube::Http http_;
    std::string version_ = "2.20261222.00.00", video_, continuation_, error_;
    std::int64_t newest_ = -1; // -1: it has never connected.

    bool post(const char* path, const char* field, const std::string& value, rapidjson::Document& reply) {
        rapidjson::StringBuffer buffer;
        rapidjson::Writer writer(buffer);
        writer.StartObject();
        writer.Key("context"); writer.StartObject(); writer.Key("client"); writer.StartObject();
        writer.Key("clientName"); writer.String("WEB");
        writer.Key("clientVersion"); writer.String(version_.c_str());
        writer.Key("hl"); writer.String("en");
        writer.EndObject(); writer.EndObject();
        writer.Key(field); writer.String(value.c_str(), static_cast<rapidjson::SizeType>(value.size()));
        writer.EndObject();
        const std::string url = std::string("https://www.youtube.com/youtubei/v1/") + path;
        const auto response = http_({"POST", url + (url.find('?') == std::string::npos ? "?" : "&") + "prettyPrint=false", buffer.GetString(), "application/json", {}, browser});
        status_ = response.status;
        reply.Parse(response.body.c_str(), response.body.size());
        return response.status == 200 && !reply.HasParseError() && reply.IsObject();
    }
    int status_ = 0;
    bool absent_ = false;
    std::string started_; // Last one known not to be scheduled: it is not asked twice.

    // `/live` also leads to a scheduled stream, with its waiting room. `updated_metadata` reports it as live;
    // `player` tells them apart. Without a clear answer it is taken as started.
    bool scheduled(const std::string& video) {
        if (video == started_) return false;
        rapidjson::Document reply;
        if (!post("player?fields=videoDetails(isUpcoming)", "videoId", video, reply)) return false;
        const auto* upcoming = detail::get(reply, {"videoDetails", "isUpcoming"});
        if (upcoming && upcoming->IsBool() && upcoming->GetBool()) return true;
        started_ = video;
        return false;
    }

    // Marks what is old and advances the time of the last message.
    void date(std::vector<Event>& events, bool first) {
        const auto before = newest_;
        for (auto& event : events) {
            auto& message = event.message;
            message.old = first ? before < 0 || message.us <= before : message.us != 0 && message.us <= before;
            newest_ = std::max(newest_, message.us);
        }
        newest_ = std::max<std::int64_t>(newest_, 0);
    }

public:
    explicit Client(youtube::Http http) : http_(std::move(http)) {}
    const std::string& error() const { return error_; }
    const std::string& video() const { return video_; }
    bool absent() const { return absent_; } // YouTube answered that the channel has no public stream.

    // Live video of a channel. Empty if it is not streaming now or it could not be found out.
    std::string findLive(const Source& source) {
        error_.clear();
        absent_ = false;
        if (!source.video.empty()) return source.video;
        if (source.page.empty()) { error_ = "Your channel name is missing"; return {}; }
        rapidjson::Document reply;
        if (!post("navigation/resolve_url", "url", source.page, reply)) {
            error_ = status_ == 404 ? "That YouTube channel does not exist" : "No connection to YouTube";
            return {};
        }
        auto id = detail::text(reply, {"endpoint", "watchEndpoint", "videoId"});
        const bool waiting = !id.empty() && scheduled(id);
        if (waiting) id.clear();
        absent_ = id.empty();
        if (absent_) error_ = waiting ? "Your channel only has a scheduled stream that has not started yet" : "The channel has no public stream right now";
        return id;
    }

    // Connects to the chat of a video and returns what had already been written.
    std::optional<std::vector<Event>> open(const std::string& video) {
        error_.clear();
        if (video != video_) newest_ = -1;
        const auto response = http_({"GET", "https://www.youtube.com/live_chat?is_popout=1&hl=en&v=" + youtube::detail::percent(video), {}, {}, {}, browser});
        if (response.status != 200) { error_ = "No connection to YouTube"; return std::nullopt; }
        if (auto version = detail::between(response.body, "\"INNERTUBE_CLIENT_VERSION\":\""); !version.empty()) version_ = version;
        const auto at = response.body.find("ytInitialData");
        const auto begin = at == std::string::npos ? at : response.body.find('{', at);
        const auto data = begin == std::string::npos ? std::string_view() : detail::object(response.body, begin);
        rapidjson::Document document;
        document.Parse(data.data(), data.size());
        const auto* chat = document.HasParseError() ? nullptr : detail::get(document, {"contents", "liveChatRenderer"});
        if (!chat) { error_ = "That stream has no chat, or it is private"; return std::nullopt; }
        // The first option is "Top chat", which hides messages; the second one brings them all.
        continuation_.clear();
        const auto* views = detail::get(*chat, {"header", "liveChatHeaderRenderer", "viewSelector", "sortFilterSubMenuRenderer", "subMenuItems"});
        if (views && views->IsArray() && views->Size() > 1) continuation_ = detail::text((*views)[1], {"continuation", "reloadContinuationData", "continuation"});
        if (continuation_.empty()) next(detail::get(*chat, {"continuations"}));
        if (continuation_.empty()) { error_ = "YouTube changed its chat: the mod needs an update"; return std::nullopt; }
        video_ = video;
        std::vector<Event> events;
        rapidjson::Document reply;
        if (!post("live_chat/get_live_chat", "continuation", continuation_, reply) || !read(reply, events)) return std::nullopt;
        date(events, true);
        return events;
    }

    // What is new since last time. Empty (nullopt) if it has to be reopened.
    std::optional<std::vector<Event>> poll() {
        error_.clear();
        rapidjson::Document reply;
        if (!post("live_chat/get_live_chat", "continuation", continuation_, reply)) {
            error_ = "No connection to the chat";
            if (status_ == 0 || status_ >= 500 || status_ == 429) return std::vector<Event>(); // A dropout: keep trying.
            return std::nullopt;
        }
        std::vector<Event> events;
        if (!read(reply, events)) return std::nullopt;
        date(events, false);
        return events;
    }

    // People watching the stream; -1 if unknown.
    int viewers() {
        rapidjson::Document reply;
        if (!post("updated_metadata", "videoId", video_, reply)) return -1;
        const auto* list = detail::get(reply, {"actions"});
        if (list && list->IsArray()) for (const auto& action : list->GetArray())
            if (const auto count = detail::text(action, {"updateViewershipAction", "viewCount", "videoViewCountRenderer", "originalViewCount"}); !count.empty()) return std::atoi(count.c_str());
        return -1;
    }

private:
    void next(const rapidjson::Value* list) {
        if (!list || !list->IsArray()) return;
        for (const auto& item : list->GetArray())
            for (const char* type : {"invalidationContinuationData", "timedContinuationData", "reloadContinuationData"})
                if (auto found = detail::text(item, {type, "continuation"}); !found.empty()) { continuation_ = found; return; }
    }
    bool read(const rapidjson::Value& reply, std::vector<Event>& events) {
        const auto* chat = detail::get(reply, {"continuationContents", "liveChatContinuation"});
        if (!chat) { error_ = "The chat has closed"; return false; }
        next(detail::get(*chat, {"continuations"}));
        detail::actions(detail::get(*chat, {"actions"}), events);
        return true;
    }
};

}
