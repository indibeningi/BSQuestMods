#include "request_service.hpp"
#include "feed.hpp"
#include "java_net.hpp"
#include "log.hpp"
#include "storage.hpp"
#include "worker.hpp"
#include <atomic>
#include <chrono>
#include <filesystem>

namespace broadcast::requests {
namespace {

namespace fs = std::filesystem;
const fs::path levels = "/sdcard/ModData/com.beatgames.beatsaber/Mods/SongCore/CustomLevels";

std::mutex mutex;
Queue queue;
std::string folder;
std::atomic<unsigned> version_{1};
std::atomic<int> openChange{-1};
std::atomic<bool> held{false};
void waitMenu() { while (held) std::this_thread::sleep_for(std::chrono::milliseconds(500)); }
Worker& lookups() { static auto* instance = new Worker; return *instance; }
Worker& downloads() { static auto* instance = new Worker; return *instance; }

void changed() { // With the mutex held.
    ++version_;
    if (!storage::writeFile(folder + "requests.json", queue.serialize())) LOG_ERROR("Could not save the request list");
}
template <class Change>
void edit(const std::string& key, Change change) {
    std::lock_guard lock(mutex);
    if (auto* item = queue.find(key)) { change(*item); changed(); }
}

std::string installed(const std::string& key) { // Folder of a map that was already there.
    std::error_code error;
    for (const auto& entry : fs::directory_iterator(levels, error)) {
        const auto name = lower(entry.path().filename().string());
        if (name == key || name.starts_with(key + " ")) return entry.path().string();
    }
    return {};
}

// Prepared aside and added to the library at once, already complete.
std::string install(const Song& song, const std::function<bool(float)>& progress) {
    if (!installed(song.key).empty()) return {};
    const auto stage = fs::path(folder) / "download" / song.key;
    const auto file = stage.string() + ".zip";
    std::error_code ignored;
    fs::remove_all(stage, ignored);
    std::string error;
    try {
        fs::create_directories(stage);
        bool downloaded = false, paused = true;
        while (!downloaded && paused) {
            waitMenu();
            paused = false;
            error.clear();
            downloaded = java::download(song.download, file, 400LL << 20, [&](float part) { paused = held; return !paused && progress(part); }, error);
        }
        waitMenu();
        if (downloaded && java::unzip(file, stage.string(), error)) {
            bool complete = false;
            for (const auto& entry : fs::directory_iterator(stage)) complete |= lower(entry.path().filename().string()) == "info.dat";
            if (!complete) error = "The map is incomplete";
        }
        // Without asking for the library lock: Map Compressor may hold it for hours, and here only a new,
        // complete folder appears at once, without touching any of the existing ones.
        if (error.empty() && installed(song.key).empty()) {
            fs::create_directories(levels);
            fs::rename(stage, levels / folderName(song));
        }
    } catch (const std::exception& e) { LOG_ERROR("Map %s: %s", song.key.c_str(), e.what()); error = "Could not save the map"; }
    fs::remove(file, ignored);
    fs::remove_all(stage, ignored);
    return error;
}

}

void hold(bool playing) { held = playing; }

void initialize(const std::string& path) {
    std::lock_guard lock(mutex);
    folder = path;
    queue.parse(storage::readFile(folder + "requests.json"));
    std::error_code ignored;
    fs::remove_all(fs::path(folder) / "download", ignored); // Leftovers of a half-done shutdown.
}

void command(const chat::Message& message, const Command& order, const RequestSettings& limits) {
    using Type = Command::Type;
    if (order.type == Type::Open || order.type == Type::Close) {
        if (!message.owner && !message.moderator) feed::notice(message.author + ": only the owner and moderators open or close requests");
        else { openChange = order.type == Type::Open; feed::notice(order.type == Type::Open ? "Requests open" : "Requests closed"); }
        return;
    }
    if (order.type == Type::Cancel) {
        std::lock_guard lock(mutex);
        if (const auto name = queue.cancel(message.authorId); !name.empty()) { changed(); feed::notice(message.author + " removes their request: " + name); }
        else feed::notice(message.author + " has no request to remove");
        return;
    }
    const bool privileged = message.owner || message.moderator;
    if (!limits.open && !privileged) return feed::notice("Requests closed: " + message.author + " asked for " + order.key);
    const bool lost = lookups().post([=] {
        const auto refuse = [&](const std::string& why) { feed::notice(message.author + " asked for " + order.key + ": " + why); };
        { std::lock_guard lock(mutex); if (const auto why = queue.check(order.key, message.authorId, limits); !why.empty()) return refuse(why); }
        const auto response = java::http({"GET", "https://api.beatsaver.com/maps/id/" + order.key, {}, {}, {}, "QuestBroadcast"});
        const auto song = response.status == 200 ? parseSong(response.body) : std::nullopt;
        if (!song) return refuse(response.status == 404 ? "that map does not exist" : "BeatSaver does not answer");
        if (const auto why = rejection(*song, limits); !why.empty() && !privileged) return refuse(why);
        const bool ready = !installed(song->key).empty();
        {
            std::lock_guard lock(mutex);
            // It may have changed while BeatSaver was answering.
            if (const auto why = queue.check(song->key, message.authorId, limits); !why.empty()) return refuse(why);
            Request request;
            request.song = *song;
            request.user = message.author;
            request.userId = message.authorId;
            if (ready) request.state = State::Ready;
            queue.items.push_back(std::move(request));
            changed();
        }
        feed::notice(message.author + " added " + song->name + " (" + song->mapper + ")");
    }, 40);
    // One notice now and then: one per dropped item would hide the rest.
    static std::chrono::steady_clock::time_point warned;
    if (const auto now = std::chrono::steady_clock::now(); lost && now - warned > std::chrono::seconds(30)) {
        warned = now;
        LOG_ERROR("Too many requests at once: the oldest are dropped");
        feed::notice("Too many requests at once: some were not noted. Request them again.");
    }
}

std::vector<Request> list() { std::lock_guard lock(mutex); return queue.items; }
unsigned version() { return version_; }
int waiting() { std::lock_guard lock(mutex); return queue.waiting(); }

void accept(const std::string& key) {
    Song song;
    {
        std::lock_guard lock(mutex);
        auto* item = queue.find(key);
        if (!item || item->state == State::Downloading || item->state == State::Ready) return;
        item->state = State::Downloading;
        item->progress = 0;
        item->problem.clear();
        song = item->song;
        changed();
    }
    downloads().post([song] {
        int shown = 0;
        const auto error = install(song, [&](float progress) {
            std::lock_guard lock(mutex);
            auto* item = queue.find(song.key);
            if (item) item->progress = progress;
            if (const int step = static_cast<int>(progress * 20); step != shown) { shown = step; ++version_; }
            return item != nullptr; // If it is removed from the list, the download stops.
        });
        LOG_INFO("Map %s: %s", song.key.c_str(), error.empty() ? "downloaded" : error.c_str());
        edit(song.key, [&](Request& item) { item.state = error.empty() ? State::Ready : State::Failed; item.problem = error; });
    });
}

void ignore(const std::string& key) { std::lock_guard lock(mutex); queue.remove(key); changed(); }
void keep(const std::string& key, bool saved) { edit(key, [&](Request& item) { item.saved = saved; }); }
void block(const std::string& key, bool user) {
    std::lock_guard lock(mutex);
    const auto* item = queue.find(key);
    if (!item) return;
    if (user) queue.blockUser(std::string(item->userId));
    else queue.blockedMaps.insert(key);
    queue.remove(key);
    changed();
}
void unblockAll() { std::lock_guard lock(mutex); queue.blockedUsers.clear(); queue.blockedMaps.clear(); changed(); }
std::size_t blocked() { std::lock_guard lock(mutex); return queue.blockedUsers.size() + queue.blockedMaps.size(); }

bool takeOpenChange(bool& open) {
    const int value = openChange.exchange(-1);
    if (value >= 0) open = value == 1;
    return value >= 0;
}

}
