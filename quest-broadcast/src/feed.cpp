#include "feed.hpp"
#include "java_net.hpp"
#include "live_watch.hpp"
#include "log.hpp"
#include "request_service.hpp"
#include "speaker.hpp"
#include "worker.hpp"
#include <sys/resource.h>
#include <unistd.h>
#include <atomic>
#include <chrono>

namespace broadcast::feed {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr float scale = 2; // Pixels per unit: a bit more than the headset resolves at that distance.

std::mutex mutex;
std::condition_variable changed;
Config config;
std::vector<Change> changes;
cards::Header header_{"Looking for the chat..."};
std::atomic<unsigned> round_{0};
std::atomic<Missing> missing_{Missing::No};
std::atomic<bool> renew_{false};
bool active = false; // Main thread only.
Worker& worker() { static auto* instance = new Worker; return *instance; }

Config current() { std::lock_guard lock(mutex); return config; }
// Without chat, voice or requests it only watches that the stream shows up on the channel.
bool reading(const Config& settings) { return settings.chat.enabled || settings.speech.enabled || settings.requests.enabled; }
void push(Change change) {
    std::lock_guard lock(mutex);
    changes.push_back(std::move(change));
    if (changes.size() > 60) changes.erase(changes.begin()); // Nobody collects them: the game is stopped.
}
void show(std::string status, bool connected, int viewers) { std::lock_guard lock(mutex); header_ = {std::move(status), viewers, connected}; }
void paint(const chat::Message& message, const Config& settings) {
    // Only what the mod answers with its own notice is hidden.
    if (settings.chat.hideCommands && settings.requests.enabled && !message.old && requests::parseCommand(message.plain())) return;
    push({Change::Type::Add, message.id, message.authorId, cards::message(message, scale, settings.chat.textScale)});
}

void attend(const chat::Event& event) {
    using Type = chat::Event::Type;
    const auto settings = current();
    if (event.type == Type::Remove) return push({Change::Type::Remove, event.target, {}, {}});
    if (event.type == Type::RemoveAuthor) return push({Change::Type::RemoveAuthor, {}, event.target, {}});
    if (event.type == Type::Replace) push({Change::Type::Remove, event.target, {}, {}});
    if (settings.chat.enabled) paint(event.message, settings);
    if (event.message.old) return;
    if (settings.speech.enabled && (settings.speech.inGame || !settings.playing))
        if (const auto text = speech::speakable(event.message, settings.speech); !text.empty()) speaker::say(text, settings.speech);
    if (settings.requests.enabled) if (const auto command = requests::parseCommand(event.message.plain())) requests::command(event.message, *command, settings.requests);
}

void run(unsigned round) {
    const auto wait = [round](std::chrono::milliseconds time) { std::unique_lock lock(mutex); return !changed.wait_for(lock, time, [&] { return round_ != round; }); };
    chat::Client client(java::http);
    std::string shown; // Last problem, so it is not repeated in the log.
    LiveWatch watch;
    while (round_ == round) {
        const auto settings = current();
        const auto source = settings.video.empty() ? chat::parseSource(settings.chat.channel) : chat::Source{settings.video, {}};
        const auto video = client.findLive(source);
        const bool absent = client.absent();
        const auto first = video.empty() || !reading(settings) ? std::nullopt : client.open(video);
        if (round_ != round) return;
        if (!first) {
            // YouTube takes a few seconds to consider the stream started.
            const bool waiting = !source.video.empty() || !source.page.empty();
            const auto step = watch.update(!video.empty(), video.empty() && absent, std::chrono::duration<double>(Clock::now().time_since_epoch()).count(), settings.canRenew);
            const auto now = step == LiveWatch::Step::Never ? Missing::Never : step == LiveWatch::Step::Ended ? Missing::Ended : Missing::No;
            if (step == LiveWatch::Step::Renew) {
                LOG_ERROR("The stream does not show up on the channel: connecting again");
                notice("YouTube is receiving the signal but has not opened the stream. Connecting again.");
                renew_ = true;
            }
            if (missing_.exchange(now) != now && now != Missing::No) {
                LOG_ERROR("YouTube is receiving the signal, but on channel %s", now == Missing::Ended ? "the stream has ended" : "no stream shows up");
                notice(now == Missing::Ended ? "Your stream has ended on YouTube, but the headset is still sending. To open another one, press End and Start."
                    : "Nobody is watching you: YouTube is receiving the signal, but there is no public stream on your channel. Open YouTube Studio > Create > Go live and leave it open.");
            }
            show(now == Missing::Ended ? "Your stream has ended on YouTube" : now == Missing::Never ? "Your stream does not show up on YouTube" : waiting ? "Waiting for the chat: " + client.error() : "Set your channel in Quest Broadcast > Chat", false, -1);
            if (!client.error().empty() && client.error() != shown) LOG_INFO("Chat: %s", (shown = client.error()).c_str());
            if (!wait(12s)) return;
            continue;
        }
        LOG_INFO("Chat connected");
        shown.clear();
        watch.update(true, false, 0, false);
        missing_ = Missing::No;
        show("Live chat", true, -1);
        push({Change::Type::Clear, {}, {}, {}});
        // Of what was already there, only what fits on the panel.
        for (std::size_t i = first->size() > 15 ? first->size() - 15 : 0; i < first->size(); ++i) attend((*first)[i]);
        auto counted = Clock::time_point(), spoken = Clock::now();
        while (round_ == round && reading(current())) {
            if (Clock::now() - counted > 30s) { counted = Clock::now(); show("Live chat", true, client.viewers()); }
            if (!wait(Clock::now() - spoken < 60s ? 2s : 4s)) return;
            const auto events = client.poll();
            if (!events) break; // Ended or expired: look for it again.
            if (!events->empty()) spoken = Clock::now();
            for (const auto& event : *events) attend(event);
        }
        if (!wait(3s)) return;
    }
}

}

void configure(Config value) {
    std::lock_guard lock(mutex);
    config = std::move(value);
}

void start() {
    if (active) return;
    active = true;
    missing_ = Missing::No;
    renew_ = false;
    const auto round = ++round_;
    { std::lock_guard lock(mutex); changes.push_back({Change::Type::Clear, {}, {}, {}}); header_ = {"Looking for the chat..."}; }
    std::thread([round] { setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10); run(round); }).detach(); // If it is still waiting for the network, it finishes by itself.
}

void stop() {
    if (!active) return;
    active = false;
    missing_ = Missing::No;
    renew_ = false;
    { std::lock_guard lock(mutex); ++round_; changes.push_back({Change::Type::Clear, {}, {}, {}}); }
    changed.notify_all();
    speaker::silence();
}

void sample() {
    if (active) return;
    { std::lock_guard lock(mutex); header_ = {"Sample chat", 128, true}; changes.push_back({Change::Type::Clear, {}, {}, {}}); }
    worker().clear();
    worker().post([] {
        const auto settings = current();
        const auto emoji = [](const char* code) { return chat::Run{"emoji", std::string("https://fonts.gstatic.com/s/e/notoemoji/15.1/") + code + "/72.png"}; };
        const auto make = [](const char* author, std::vector<chat::Run> runs) { chat::Message out; out.author = author; out.runs = std::move(runs); return out; };
        std::vector<chat::Message> all;
        all.push_back(make("@lucia", {{"Hi! How is the stream going?", {}}}));
        all.push_back(make("@moderator", {{"Welcome ", {}}, emoji("1f602")}));
        all.back().moderator = true;
        all.push_back(make("@pablo", {{"!bsr 25f", {}}}));
        all.push_back(make("@marta", {{"What a combo, keep it up ", {}}, emoji("1f601")}));
        all.back().kind = chat::Kind::Paid;
        all.back().amount = "5,00 €";
        all.back().headerColor = 0xFF00BFA5; all.back().bodyColor = 0xFF1DE9B6; all.back().headerText = all.back().bodyText = 0xFF000000;
        all.push_back(make("@yourchannel", {{"Thanks for coming. This message is long to show how it wraps onto a new line.", {}}}));
        all.back().owner = true;
        all.push_back(make("@new", {}));
        all.back().kind = chat::Kind::Member;
        all.back().headline = {{"Welcome to the channel", {}}};
        for (const auto& message : all) {
            paint(message, settings);
            if (message.plain().starts_with("!bsr")) push({Change::Type::Add, {}, {}, cards::notice(message.author + " added Song name (artist)", scale, settings.chat.textScale)});
        }
    });
}

std::vector<Change> take() { std::lock_guard lock(mutex); return std::exchange(changes, {}); }
cards::Header header() { std::lock_guard lock(mutex); return header_; }
Missing missing() { return missing_; }
bool takeRenew() { return renew_.exchange(false); }

void notice(const std::string& text) {
    worker().post([text] { push({Change::Type::Add, {}, {}, cards::notice(text, scale, current().chat.textScale)}); }, 20);
}

}
