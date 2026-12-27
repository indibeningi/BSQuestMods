// Development-only integration runner. CMake excludes this translation unit
// unless QMC_DEVICE_VALIDATION is explicitly enabled. It never discovers the
// user's song libraries or reads/writes the normal compressor configuration.
#include "compressor.hpp"
#include "restore.hpp"
#include "restore_library.hpp"
#include "quest_restore.hpp"
#include "paper2_scotland2/shared/logger.hpp"
#include "bsml/shared/BSML/MainThreadScheduler.hpp"
#include "bsml/shared/BSML/FlowCoordinators/MainMenuHolderFlowCoordinator.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <sys/resource.h>
#include <thread>

namespace qmc::quest {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr auto logger = Paper::ConstLoggerContext("QuestMapCompressor_DeviceValidation");
const fs::path validationDir = "/sdcard/ModData/com.beatgames.beatsaber/Mods/QuestMapCompressorValidation";
const fs::path fixtureDir = validationDir / "maps";
std::atomic_bool started{false};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
struct Deadline {
    std::atomic_bool cancel{false};
    std::mutex mutex;
    std::condition_variable changed;
    bool finished = false;
    std::thread timer;
    Deadline() : timer([this] {
        std::unique_lock lock(mutex);
        if (!changed.wait_for(lock, std::chrono::minutes(9), [this] { return finished; })) {
            cancel = true;
            logger.error("Device validation deadline reached; cancelling fixture work");
        }
    }) {}
    ~Deadline() {
        { std::lock_guard lock(mutex); finished = true; }
        changed.notify_all();
        timer.join();
    }
    void settle() {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(10), [this] { return cancel.load(); });
    }
};
std::string binary(const fs::path& file, std::atomic_bool& cancel) {
    std::ifstream in(file, std::ios::binary);
    require(bool(in), "Cannot read fixture file");
    std::string result;
    result.reserve(static_cast<std::size_t>(fs::file_size(file)));
    char buffer[65536];
    while (in) {
        backgroundCheckpoint(cancel);
        in.read(buffer, sizeof(buffer));
        result.append(buffer, static_cast<std::size_t>(in.gcount()));
    }
    require(!in.bad(), "Fixture file read failed");
    return result;
}
bool within(const fs::path& child, const fs::path& parent) {
    const auto relative = child.lexically_relative(parent);
    return !relative.empty() && *relative.begin() != "..";
}
void saveReport(const Json& report) {
    require(!fs::is_symlink(validationDir), "Validation directory must not be a symlink");
    fs::create_directories(validationDir);
    const auto temporary = validationDir / "result.json.uploading";
    std::ofstream out(temporary, std::ios::binary);
    out << report.dump(2);
    out.close();
    require(bool(out), "Cannot save device validation report");
    fs::rename(temporary, validationDir / "result.json");
}
void runValidation() {
    setpriority(PRIO_PROCESS, 0, 15);
    const auto start = Clock::now();
    Json report{{"validation", "isolated-device-compress-restore"}, {"passed", false},
                {"fixture_root", fixtureDir.string()}, {"phase", "waiting-for-menu"},
                {"maps", Json::array()}, {"files", Json::array()},
                {"network", Json::array()}};
    try {
        Deadline deadline;
        logger.info("Device validation waiting 10 seconds for the menu; fixtures={}", fixtureDir.string());
        deadline.settle();
        backgroundCheckpoint(deadline.cancel);
        report["phase"] = "snapshot";
        require(!fs::is_symlink(validationDir) && !fs::is_symlink(fixtureDir),
                "Validation fixtures must not be symlinks");
        require(fs::is_directory(fixtureDir), "Isolated device validation fixtures are absent");
        const auto canonicalRoot = fs::canonical(fixtureDir);
        const auto canonicalValidation = fs::canonical(validationDir);
        require(within(canonicalRoot, canonicalValidation), "Fixture root escapes validation directory");
        std::vector<ScanError> scanErrors;
        const auto maps = discover(canonicalRoot, &scanErrors, &deadline.cancel);
        require(scanErrors.empty() && maps.size() == 3, "Device validation requires exactly three valid fixture maps");
        std::map<fs::path, std::string> originals;
        std::uintmax_t totalBytes = 0;
        for (const auto& map : maps) {
            backgroundCheckpoint(deadline.cancel);
            require(within(fs::canonical(map.directory), canonicalRoot), "Fixture map escapes validation directory");
            require(!fs::exists(map.directory / ".qmc-originals.json"), "Device fixtures must be clean original maps");
            for (const auto& audio : map.audio) {
                const auto info = inspect(audio);
                require(info.codec == "vorbis" && info.previousTarget == 0,
                        "Device fixtures must contain uncompressed original Vorbis audio");
            }
            const auto hash = mapHash(map.directory, &deadline.cancel);
            report["maps"].push_back({{"path", map.directory.string()}, {"name", map.name}, {"hash_before", hash}});
            for (const auto& entry : fs::recursive_directory_iterator(map.directory)) {
                backgroundCheckpoint(deadline.cancel);
                require(!entry.is_symlink(), "Device fixtures must not contain symlinks");
                if (!entry.is_regular_file()) continue;
                const auto path = fs::canonical(entry.path());
                require(within(path, canonicalRoot), "Fixture file escapes validation directory");
                const auto size = fs::file_size(path);
                constexpr std::uintmax_t maximumSnapshotBytes = 256ULL * 1024 * 1024;
                require(size <= maximumSnapshotBytes - totalBytes, "Device fixture snapshots exceed 256 MiB limit");
                totalBytes += size;
                originals.emplace(path, binary(path, deadline.cancel));
            }
        }
        report["original_bytes"] = totalBytes;
        logger.info("Device validation snapshotted {} maps / {} files / {} bytes", maps.size(), originals.size(), totalBytes);
        report["phase"] = "compression";
        Options compressionOptions;
        compressionOptions.apply = true;
        const auto progress = [](const std::string& message) { logger.info("Device validation progress: {}", message); };
        report["compression"] = qmc::run(canonicalRoot, compressionOptions, deadline.cancel, progress);
        unsigned compressed = 0, compressionErrors = 0;
        for (const auto& row : report["compression"]["files"]) {
            if (row["status"] == "compressed") ++compressed;
            if (row["status"] == "error") ++compressionErrors;
        }
        report["compressed_audio"] = compressed;
        require(!compressionErrors && !deadline.cancel && compressed >= 3,
                "Device fixture compression did not convert all three maps successfully");
        for (auto& row : report["maps"]) {
            const fs::path directory = row["path"].get<std::string>();
            row["hash_compressed"] = mapHash(directory, &deadline.cancel);
            require(row["hash_compressed"] == row["hash_before"], "Compression changed a fixture map hash");
        }
        report["phase"] = "network-restoration";
        logger.info("Device validation starting real HTTPS restoration of {} compressed audio files with 3 workers", compressed);
        std::atomic_uint activeDownloads{0}, peakDownloads{0};
        std::mutex networkMutex;
        const auto realDownload = memoryDownload(true);
        const virtualmap::Fetch trackedDownload = [&](const std::string& url, std::size_t maximum, std::atomic_bool& cancelled) {
            const auto current = ++activeDownloads;
            auto previous = peakDownloads.load();
            while (previous < current && !peakDownloads.compare_exchange_weak(previous, current)) {}
            struct Active { std::atomic_uint& value; ~Active() { --value; } } active{activeDownloads};
            Json request{{"url", url}, {"maximum_bytes", maximum}, {"success", false}};
            const auto began = Clock::now();
            logger.info("Device validation HTTP begin: {} (active={})", url, current);
            std::vector<std::uint8_t> content;
            try {
                content = realDownload(url, maximum, cancelled);
                request["success"] = true;
                request["bytes"] = content.size();
                request["seconds"] = std::chrono::duration<double>(Clock::now() - began).count();
                logger.info("Device validation HTTP complete: {} bytes={} seconds={}", url,
                            request["bytes"].get<std::uintmax_t>(), request["seconds"].get<double>());
            } catch (const std::exception& error) {
                request["error"] = error.what();
                request["seconds"] = std::chrono::duration<double>(Clock::now() - began).count();
                { std::lock_guard lock(networkMutex); report["network"].push_back(request); }
                logger.error("Device validation HTTP failed: {} : {}", url, error.what());
                throw;
            }
            std::lock_guard lock(networkMutex);
            report["network"].push_back(std::move(request));
            return content;
        };
        RestoreOptions restoreOptions;
        restoreOptions.workers = 3;
        report["restoration"] = restoreLibraries({canonicalRoot}, restoreOptions, trackedDownload, deadline.cancel, progress);
        report["peak_parallel_http_requests"] = peakDownloads.load();
        report["phase"] = "verify-original-bytes";
        bool bytesMatch = true;
        for (const auto& [file, original] : originals) {
            backgroundCheckpoint(deadline.cancel);
            Json row{{"path", file.lexically_relative(canonicalRoot).generic_string()},
                     {"bytes_before", original.size()}, {"exists_after", fs::is_regular_file(file)}};
            const bool exists = fs::is_regular_file(file);
            row["bytes_after"] = exists ? fs::file_size(file) : 0;
            row["byte_exact"] = exists && binary(file, deadline.cancel) == original;
            bytesMatch = bytesMatch && row["byte_exact"].get<bool>();
            report["files"].push_back(std::move(row));
        }
        for (auto& row : report["maps"]) {
            const fs::path directory = row["path"].get<std::string>();
            row["hash_after"] = mapHash(directory, &deadline.cancel);
            row["hash_unchanged"] = row["hash_after"] == row["hash_before"];
            row["original_metadata_cleared"] = !fs::exists(directory / ".qmc-originals.json");
            bytesMatch = bytesMatch && row["hash_unchanged"].get<bool>() && row["original_metadata_cleared"].get<bool>();
        }
        const auto& restoration = report["restoration"];
        report["passed"] = bytesMatch && !deadline.cancel && restoration["errors"] == 0 &&
                           restoration["safe_to_uninstall"] == true &&
                           restoration["restored_audio"] == compressed && peakDownloads == 3;
        report["phase"] = "complete";
        report["cancelled"] = deadline.cancel.load();
        logger.info("Device validation complete: passed={}, restored={}, peak_http={}, byte_exact={}",
                    report["passed"].get<bool>(), restoration["restored_audio"].get<unsigned>(),
                    peakDownloads.load(), bytesMatch);
    } catch (const std::exception& error) {
        report["error"] = error.what();
        logger.error("Device validation failed during {}: {}", report["phase"].get<std::string>(), error.what());
    } catch (...) {
        report["error"] = "Unknown device validation exception";
        logger.error("Device validation failed with an unknown exception");
    }
    report["seconds"] = std::chrono::duration<double>(Clock::now() - start).count();
    try {
        saveReport(report);
        logger.info("Device validation report saved: {}", (validationDir / "result.json").string());
        BSML::MainThreadScheduler::Schedule([] {
            if (backgroundPaused()) return;
            try {
                if (auto* registration = BSML::MainMenuRegistration::get_registration("Map Compressor")) registration->Present();
            } catch (const std::exception& error) {
                logger.error("Cannot present validation UI: {}", error.what());
            }
        });
    } catch (const std::exception& error) {
        logger.error("Cannot save device validation report: {}", error.what());
    }
}
}
void beginDeviceValidation() {
    extern bool beginOpusValidationIfRequested();
    if(beginOpusValidationIfRequested())return;
    extern bool beginMenuValidationIfRequested();
    if (beginMenuValidationIfRequested()) return;
    if (started.exchange(true)) return;
    try { std::thread(runValidation).detach(); }
    catch (const std::exception& error) { logger.error("Cannot start device validation: {}", error.what()); }
}
}
