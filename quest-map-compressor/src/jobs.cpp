#include "jobs.hpp"
#include "storage.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>

namespace qmc {
namespace {
using Json = nlohmann::json;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void validate(const Options& options) {
    require(options.codec == "opus" || options.codec == "vorbis", "Invalid pending compression codec");
    require(options.bitrateKbps >= 96 && options.bitrateKbps <= 320, "Invalid pending compression bitrate");
    require(std::isfinite(options.minimumSaving) && options.minimumSaving >= 0 && options.minimumSaving < 1,
            "Invalid pending compression minimum saving");
    require(options.apply && !options.minifyJson, "Pending jobs must compress audio only");
}
std::optional<PendingJob> decode(const Json& data) {
    if (data.is_null()) return {};
    require(data.is_object() && (data.at("schema") == 1 || data.at("schema") == 2), "Invalid library job state");
    const auto operation = data.at("operation").get<std::string>();
    require(operation == "compression" || operation == "restore", "Invalid library operation");
    auto state = data.at("state").get<std::string>();
    if (state == "completed" || state == "cancelled") return {};
    require(state == "pending", "Invalid compression job disposition");
    PendingJob job;
    job.operation = operation;
    job.attempts = data.value("attempts", 0u);
    job.retryAfter = data.value("retry_after", std::int64_t(0));
    require(job.attempts <= 100000 && job.retryAfter >= 0, "Invalid retry state");
    job.id = data.at("id").get<std::string>();
    require(!job.id.empty() && job.id.size() <= 128, "Invalid pending compression id");
    const auto& options = data.at("options");
    job.options.codec = options.at("codec").get<std::string>();
    job.options.bitrateKbps = options.at("bitrate_kbps").get<int>();
    job.options.minimumSaving = options.at("minimum_saving").get<double>();
    job.options.apply = true; job.options.minifyJson = false;
    validate(job.options);
    const auto& roots = data.at("roots");
    require(roots.is_array() && !roots.empty() && roots.size() <= 64, "Invalid pending library list");
    std::set<fs::path> seen;
    for (const auto& value : roots) {
        const auto text = value.get<std::string>();
        require(!text.empty() && text.size() <= 4096 && text.find('\0') == std::string::npos, "Invalid pending library path");
        fs::path root(text);
        require(root.is_absolute() && root.lexically_normal() == root && seen.insert(root).second,
                "Pending library paths must be absolute, normalized and unique");
        job.roots.push_back(std::move(root));
    }
    return job;
}
void retainCleanupRoots(Json& data,const Json& extra,const Json& current=Json::array()) {
    std::set<std::string> roots;
    for(const auto& value:data.value("cleanup_roots",Json::array()))roots.insert(value.get<std::string>());
    for(const auto& value:extra) {
        if(std::find(current.begin(),current.end(),value)==current.end())roots.insert(value.get<std::string>());
    }
    require(roots.size()<=64,"Finish pending cleanup before adding more libraries");
    if(!roots.empty())data["cleanup_roots"]=roots;
}
Json terminal(const char* state, const Json& previous = Json()) {
    Json result{{"schema", 2}, {"operation", "compression"}, {"state", state}};
    if (previous.is_object()) for (const auto* key : {"auto_compress", "cleanup_roots"})
        if (previous.contains(key)) result[key] = previous[key];
    return result;
}
}
JobStore::JobStore(fs::path path, Writer persist) : file(std::move(path)), writer(std::move(persist)) {
    if (!writer) writer = [](const fs::path& destination, const Json& data) {
        if (!destination.parent_path().empty()) fs::create_directories(destination.parent_path());
        storage::writeJson(destination, data);
    };
}
Json JobStore::read() {
    if (!fs::exists(file)) return Json();
    require(fs::is_regular_file(file) && fs::file_size(file) <= 1024 * 1024, "Compression job state exceeds size limit");
    std::ifstream input(file, std::ios::binary);
    require(bool(input), "Cannot open pending compression state");
    auto data = Json::parse(input);
    require(!input.bad(), "Cannot read pending compression state");
    return data;
}
std::optional<PendingJob> JobStore::load() {
    std::lock_guard lock(mutex);
    return decode(read());
}
PendingJob JobStore::save(PendingJob job) {
    validate(job.options);
    require(job.operation == "compression" || job.operation == "restore", "Invalid library operation");
    require(!job.roots.empty() && job.roots.size() <= 64, "Invalid compression library list");
    std::set<fs::path> seen;
    std::vector<fs::path> canonical;
    for (const auto& path : job.roots) {
        auto root = fs::canonical(path);
        require(fs::is_directory(root), "Pending library is not a directory");
        if (seen.insert(root).second) canonical.push_back(std::move(root));
    }
    job.roots = std::move(canonical);
    if (job.id.empty()) {
        static std::atomic_uint serial{0};
        job.id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial);
    }
    Json roots = Json::array();
    for (const auto& root : job.roots) roots.push_back(root.generic_string());
    Json data{{"schema", 2}, {"operation", job.operation}, {"state", "pending"}, {"id", job.id},
              {"options", {{"codec", job.options.codec}, {"bitrate_kbps", job.options.bitrateKbps}, {"minimum_saving", job.options.minimumSaving}}},
              {"roots", std::move(roots)}};
    decode(data); // Save and load enforce identical validation.
    std::lock_guard lock(mutex);
    const auto previous = read();
    if (previous.is_object()) for (const auto* key : {"auto_compress", "cleanup_roots"})
        if (previous.contains(key)) data[key] = previous[key];
    if(previous.is_object() && previous.value("state",std::string())=="pending" && previous.contains("roots"))
        retainCleanupRoots(data,previous["roots"],data["roots"]);
    if (job.operation == "restore") data["auto_compress"] = false;
    writer(file, data);
    return job;
}
void JobStore::cancel() {
    std::lock_guard lock(mutex);
    Json previous;
    try { previous = read(); } catch (...) { /* Explicit discard repairs invalid state. */ }
    auto data = terminal("cancelled", previous);
    data["auto_compress"] = false;
    if (previous.is_object() && previous.value("state", std::string()) == "pending" && previous.contains("roots"))
        retainCleanupRoots(data,previous["roots"]);
    writer(file, data);
}
void JobStore::cancelAndDisableAuto(const fs::path& configFile, Json config) {
    require(config.is_object(), "Invalid compression configuration");
    config["auto_compress"] = false;
    // The tombstone AND automatic preference have one commit point. The old
    // config is only a compatibility mirror, never authoritative at startup.
    cancel();
    try { writer(configFile, config); } catch (...) { /* Authoritative state is durable. */ }
}
void JobStore::complete(const std::string& id) {
    std::lock_guard lock(mutex);
    const auto data = read(); auto current = decode(data);
    if (current && current->id == id) writer(file, terminal("completed", data));
}
bool JobStore::autoEnabled(bool legacyValue) {
    std::lock_guard lock(mutex); const auto data = read(); decode(data);
    return data.is_object() ? data.value("auto_compress", legacyValue) : legacyValue;
}
void JobStore::setAuto(bool enabled) {
    std::lock_guard lock(mutex); auto data = read(); decode(data);
    if (data.is_null()) data = terminal("completed");
    data["schema"] = 2; data["auto_compress"] = enabled;
    writer(file, data);
}
void JobStore::defer(const std::string& id) {
    std::lock_guard lock(mutex); auto data = read(); const auto current = decode(data);
    if (!current || current->id != id) return;
    const auto attempts = std::min(current->attempts + 1, 100000u);
    data["attempts"] = attempts;
    const auto delay = std::min(1800u, 30u << std::min(attempts - 1, 6u));
    data["retry_after"] = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count() + delay;
    writer(file, data);
}
std::vector<fs::path> JobStore::cleanupRoots() {
    std::lock_guard lock(mutex); const auto data = read();
    std::vector<fs::path> result;
    if (!data.is_object() || !data.contains("cleanup_roots")) return result;
    const auto& roots = data.at("cleanup_roots");
    require(roots.is_array() && roots.size() <= 64, "Invalid cleanup roots");
    for (const auto& value : roots) {
        auto root = fs::path(value.get<std::string>());
        require(root.is_absolute() && root.lexically_normal() == root, "Invalid cleanup path");
        result.push_back(std::move(root));
    }
    return result;
}
void JobStore::cleanupComplete() {
    std::lock_guard lock(mutex); auto data = read();
    if (data.is_object() && data.erase("cleanup_roots")) writer(file, data);
}
}
