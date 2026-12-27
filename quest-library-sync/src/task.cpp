#include "task.hpp"
#include "storage.hpp"
#include <chrono>
#include <set>

namespace qls {
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::string key(bool playlist, const std::string& id) { return (playlist ? "P:" : "M:") + id; }
bool all(const Json& task, const char* field) {
    if (!task.value("inventoried", false)) return false;
    for (const auto& row : task.at("items")) if (!row.at(field).get<bool>()) return false;
    return true;
}
bool active(const Json& task) { return task.at("status") != "cancelled" && task.at("status") != "completed"; }
Json paths(const std::vector<fs::path>& paths) {
    auto result = Json::array(); for (const auto& path : paths) result.push_back(path.string()); return result;
}
void safeDirectory(const fs::path& path) {
    for (auto part = path; !part.empty() && part != part.parent_path(); part = part.parent_path())
        require(!fs::is_symlink(fs::symlink_status(part)), "Symlink in the state folder");
    fs::create_directories(path);
}
}
bool pendingTask(const Options& options) {
    // A task that cannot be read, or is for other folders, can never continue. It
    // only holds progress, so the next one simply takes its place.
    try { return fs::exists(options.state / "task.json") && Task(options).pending(); }
    catch (const std::exception&) { return false; }
}
Task::Task(const Options& options) : options_(options), data_(parseJson(readText(options.state / "task.json", 64ULL * 1024 * 1024))) {
    require(data_.at("schema") == 3, "Unknown task schema");
    require(data_.at("roots") == paths(options.roots) && data_.at("playlist_roots") == paths(options.playlistRoots), "Library roots changed");
    const auto id = data_.at("id").get<std::string>();
    require(!id.empty() && id.find_first_not_of("0123456789-") == std::string::npos, "Invalid task ID");
    const auto mode = data_.at("mode").get<std::string>();
    require(mode == "playlists" || mode == "maps" || mode == "both", "Unknown task mode");
    require(data_.at("items").is_object() && data_.at("inventoried").is_boolean() && data_.at("status").is_string(), "Invalid task inventory");
    for (const auto& item : data_.at("items")) require(item.at("applied").is_boolean(), "Invalid task item");
}
std::shared_ptr<Task> Task::create(const Options& options, const std::string& mode) {
    require(mode == "playlists" || mode == "maps" || mode == "both", "Unknown task mode");
    require(!pendingTask(options), "A task is already pending; cancel it before starting another");
    safeDirectory(options.state);
    static std::atomic_uint serial{0};
    const auto id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial);
    storage::writeJson(options.state / "task.json", {{"schema", 3}, {"id", id}, {"mode", mode}, {"status", "preparing"},
        {"roots", paths(options.roots)}, {"playlist_roots", paths(options.playlistRoots)}, {"inventoried", false},
        {"items", Json::object()}});
    if (options.boundary) options.boundary("task-created");
    return std::make_shared<Task>(options);
}
void Task::save(Json next) {
    storage::writeJson(options_.state / "task.json", next); data_ = std::move(next);
    dirty_ = false; saved_ = std::chrono::steady_clock::now();
}
void Task::checkpoint(bool force) {
    if (!dirty_ || (!force && std::chrono::steady_clock::now() - saved_ < std::chrono::seconds(5))) return;
    saved_ = std::chrono::steady_clock::now();
    // A full disk must not turn finished items into failures; it is tried again.
    try { storage::writeJson(options_.state / "task.json", data_); dirty_ = false; } catch (const std::exception&) {}
}
size_t postponedItems(const Json& task, const std::string& reason) {
    size_t count = 0;
    for (const auto& item : task.at("items")) count += item.value("postponed", std::string()) == reason;
    return count;
}
std::string describeProgress(const Json& task) {
    size_t done = 0, skipped = 0;
    const auto& items = task.at("items");
    for (const auto& item : items) {
        done += item.at("applied").get<bool>();
        skipped += item.value("skipped", false);
    }
    const auto space = postponedItems(task, "space"), restart = postponedItems(task, "restart");
    return "Checked: " + std::to_string(done) + "/" + std::to_string(items.size()) +
        " · New maps: " + std::to_string(task.value("installed", 0)) +
        (skipped ? " · Skipped: " + std::to_string(skipped) : "") +
        (space ? " · No space: " + std::to_string(space) : "") +
        (restart ? " · On next start: " + std::to_string(restart) : "");
}
std::string Task::progressText() const { std::lock_guard guard(mutex_); return describeProgress(data_); }
size_t Task::doneCount() const {
    std::lock_guard guard(mutex_); size_t count = 0;
    for (const auto& item : data_.at("items")) count += item.at("applied").get<bool>();
    return count;
}
std::string Task::lastError() const {
    std::lock_guard guard(mutex_);
    for (const auto& item : data_.at("items"))
        if (!item.at("applied").get<bool>() && item.contains("error")) return item.at("error").get<std::string>();
    return {};
}
Json Task::snapshot() const { std::lock_guard guard(mutex_); return data_; }
bool Task::pending() const { std::lock_guard guard(mutex_); return active(data_); }
void Task::cancel() {
    std::lock_guard guard(mutex_); if (!active(data_)) return;
    auto next = data_; next["status"] = "cancelled";
    try { save(next); }
    catch (const std::exception&) {
        // Without room to write it down, no task at all means the same.
        fs::remove(options_.state / "task.json"); data_ = std::move(next); dirty_ = false;
    }
    if (options_.boundary) options_.boundary("task-cancelled");
}
void Task::inventory(const std::vector<fs::path>& lists, const std::vector<std::string>& hashes) {
    std::lock_guard guard(mutex_); if (!active(data_)) return;
    auto next = data_; std::set<std::string> present;
    for (const auto& path : lists) present.insert(key(true, path.string()));
    for (const auto& hash : hashes) present.insert(key(false, hash));
    if (!next.at("inventoried").get<bool>()) {
        auto mode = next.at("mode").get<std::string>();
        for (const auto& id : present) {
            if ((id.starts_with("P:") && mode == "maps") || (id.starts_with("M:") && mode == "playlists")) continue;
            next["items"][id] = {{"applied", false}};
        }
        next["inventoried"] = true;
    } else {
        // A successful commit may have removed an old hash just before process
        // death, preceding its item checkpoint. Reconcile with the recovered disk.
        for (auto it = next["items"].begin(); it != next["items"].end(); ++it) if (!present.contains(it.key())) {
            it.value()["applied"] = true;
            it.value()["note"] = "No longer in the active library; preserved/previously committed";
        }
    }
    if (next != data_) save(std::move(next));
    if (options_.boundary) options_.boundary("task-inventory");
}
Json Task::pass(std::atomic_bool& cancel, const Download& network, const std::function<void(std::string)>& progress) {
    require(pending(), "Task is already cancelled or completed");
    const auto initial = snapshot();
    const auto mode = initial.at("mode").get<std::string>();
    auto opt = options_; opt.verifyOnly = false; opt.replaces = mode == "both";
    opt.mapLimit = 0; opt.afterHash.clear(); opt.checkedHash = {};
    opt.inventory = [this](const auto& lists, const auto& hashes) { inventory(lists, hashes); };
    opt.includeItem = [&](bool playlist, const std::string& id) {
        std::lock_guard guard(mutex_);
        auto found = data_.at("items").find(key(playlist, id));
        if (!active(data_) || found == data_.at("items").end()) return false;
        return !found->at("applied").get<bool>();
    };
    opt.installed = [&](const std::string& hash, long long stageMs, long long commitMs) {
        {
            std::lock_guard guard(mutex_);
            data_["installed"] = data_.value("installed", 0) + 1; dirty_ = true; checkpoint();
        }
        if (options_.installed) options_.installed(hash, stageMs, commitMs);
    };
    opt.itemDone = [&](bool playlist, const std::string& id) {
        std::lock_guard guard(mutex_);
        auto& row = data_["items"][key(playlist, id)];
        row["applied"] = true; row.erase("error"); row.erase("attempts");
        dirty_ = true; checkpoint();
        if (options_.boundary) options_.boundary("task-item-applied");
    };
    opt.itemFailed = [&](bool playlist, const std::string& id, const std::string& error, Failure reason) {
        std::lock_guard guard(mutex_);
        auto& row = data_["items"][key(playlist, id)]; row["error"] = error;
        // Without a connection no item is to blame, and nothing is given up.
        if (!cancel && reason != Failure::offline) {
            const int attempts = row.value("attempts", 0) + 1; row["attempts"] = attempts;
            // What cannot succeed now is left for the next check, so that this
            // task always ends instead of trying forever.
            if (reason == Failure::space || reason == Failure::restart) {
                row["applied"] = true; row["postponed"] = reason == Failure::space ? "space" : "restart";
            } else if (reason == Failure::permanent || attempts >= 8) { row["applied"] = true; row["skipped"] = true; }
        }
        dirty_ = true; checkpoint();
    };
    struct Flush {
        Task& task;
        ~Flush() { try { std::lock_guard guard(task.mutex_); task.checkpoint(true); } catch (...) {} }
    } flush{*this};
    auto reports = Json::array();
    const auto wanted = [&](bool playlist) {
        std::lock_guard guard(mutex_);
        if (!data_.at("inventoried").get<bool>() || fs::exists(options_.state / "active.json")) return true;
        for (auto it = data_.at("items").begin(); it != data_.at("items").end(); ++it)
            if (it.key().starts_with(playlist ? "P:" : "M:") && !it->at("applied").get<bool>()) return true;
        return false;
    };
    // Both share one scan of the library.
    const bool lists = mode != "maps" && wanted(true);
    if (lists || (mode != "playlists" && wanted(false))) reports.push_back(run(opt, lists, cancel, network, progress));
    {
        std::lock_guard guard(mutex_); auto next = data_; next["last_reports"] = reports;
        if (active(next)) next["status"] = all(next, "applied") ? "completed" : "preparing";
        data_ = std::move(next); dirty_ = true; checkpoint(true);
        if (options_.boundary) options_.boundary("task-pass");
    }
    return snapshot();
}
}
