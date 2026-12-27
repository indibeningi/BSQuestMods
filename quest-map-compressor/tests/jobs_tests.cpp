#include "jobs.hpp"
#include "storage.hpp"
#include "serial_executor.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using Json = nlohmann::json;
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
template<class Function> void rejects(Function action, const char* message) {
    bool rejected = false; try { action(); } catch (const std::exception&) { rejected = true; }
    check(rejected, message);
}
Json read(const qmc::fs::path& file) { std::ifstream input(file); return Json::parse(input); }
qmc::PendingJob request(const qmc::fs::path& library) {
    qmc::PendingJob job; job.options.apply = true; job.options.codec = "opus";
    job.options.bitrateKbps = 144; job.options.minimumSaving = 0.05; job.roots = {library}; return job;
}
}
int main() {
    try {
        const auto folder = qmc::fs::temp_directory_path() / ("qmc-jobs-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        qmc::fs::create_directories(folder / "library");
        struct Cleanup { qmc::fs::path path; ~Cleanup() { std::error_code error; qmc::fs::remove_all(path, error); } } cleanup{folder};
        const auto file = folder / "pending-compression.json", config = folder / "config.json";
        qmc::JobStore store(file);
        check(!store.load(), "Missing state should not create a job");
        const auto freshFile = folder / "new-install/Mods/QuestMapCompressor/pending-compression.json";
        check(!qmc::fs::exists(freshFile.parent_path()), "Fresh install fixture unexpectedly exists");
        qmc::JobStore fresh(freshFile);
        const auto freshSaved = fresh.save(request(folder / "library"));
        check(qmc::fs::is_regular_file(freshFile) && qmc::JobStore(freshFile).load()->id == freshSaved.id,
              "Fresh install must create the missing state directory before persistence");
        qmc::storage::writeJson(config, {{"auto_compress", false}});
        auto original = request(folder / "library");
        auto saved = store.save(original);
        original.options.codec = "vorbis"; original.options.bitrateKbps = 320; original.options.minimumSaving = 0.9;
        qmc::JobStore restarted(file);
        auto resumed = restarted.load();
        check(resumed && resumed->id == saved.id && resumed->options.codec == "opus" && resumed->options.bitrateKbps == 144 &&
              resumed->options.minimumSaving == 0.05 && resumed->roots == saved.roots,
              "Manual job must resume its immutable snapshot even with automatic compression off");
        check(!read(config).at("auto_compress").get<bool>(), "Manual resume must not enable automatic scans");
        qmc::storage::writeJson(config, {{"auto_compress", true}});
        auto automatic = store.save(request(folder / "library"));
        check(qmc::JobStore(file).load()->id == automatic.id, "Automatic request must survive restart");
        store.complete(saved.id);
        check(store.load()->id == automatic.id, "Stale completion must not clear another job");
        store.complete(automatic.id);
        check(!qmc::JobStore(file).load(), "Completed job must not resume");
        auto cancelled = store.save(request(folder / "library"));
        store.cancelAndDisableAuto(config, {{"auto_compress", true}, {"codec", "opus"}, {"bitrate_kbps", 144}});
        store.complete(cancelled.id);
        const auto afterRestart = qmc::JobStore(file).load();
        const auto restoredConfig = read(config);
        const bool wouldStart = afterRestart.has_value() || restoredConfig.value("auto_compress", false);
        check(!wouldStart && read(file).at("state") == "cancelled", "Cancel must prevent pending AND automatic restarts");
        check(restoredConfig.at("codec") == "opus", "Cancelling must preserve other settings");
        saved = store.save(request(folder / "library"));
        const auto beforeFailure = read(file);
        qmc::JobStore failed(file, [](const auto&, const auto&) { throw std::runtime_error("disk full"); });
        rejects([&] { failed.save(request(folder / "library")); }, "Failed persistence must be surfaced");
        check(read(file) == beforeFailure, "Failed save must preserve the pending request");
        rejects([&] { failed.cancelAndDisableAuto(config, {{"auto_compress", true}}); }, "Config failure must prevent claiming cancellation");
        check(store.load()->id == saved.id, "Config failure must leave pending state intact");
        qmc::JobStore cancelFailure(file, [&](const auto& destination, const auto& data) {
            if (destination == file) throw std::runtime_error("state write failed");
            qmc::storage::writeJson(destination, data);
        });
        rejects([&] { cancelFailure.cancelAndDisableAuto(config, {{"auto_compress", true}}); }, "Cancellation state failure must be surfaced");
        check(!read(config).at("auto_compress").get<bool>() && store.load()->id == saved.id,
              "Failed authoritative cancellation must preserve the old job");
        qmc::storage::writeJson(config, {{"auto_compress",true}});
        store.setAuto(true);
        qmc::JobStore mirrorFailure(file, [&](const auto& destination, const auto& data) {
            if(destination==config)throw std::runtime_error("mirror unavailable");
            qmc::storage::writeJson(destination,data);
        });
        mirrorFailure.cancelAndDisableAuto(config,{{"auto_compress",true}});
        check(!store.load() && !store.autoEnabled(true) && read(config).at("auto_compress").get<bool>(),
              "Atomic cancellation must win over a stale config mirror after restart");
        check(store.cleanupRoots()==std::vector<qmc::fs::path>{qmc::fs::canonical(folder/"library")},"Cancellation lost cleanup ownership roots");
        store.cleanupComplete();check(store.cleanupRoots().empty(),"Cleanup completion not persisted");
        auto restoration=request(folder/"library");restoration.operation="restore";
        store.setAuto(true);const auto restoring=store.save(restoration);
        check(store.load()->operation=="restore" && !store.autoEnabled(true),"Restoration and disabling automatic compression need one commit");
        store.defer(restoring.id);check(store.load()->attempts==1 && store.load()->retryAfter>0,"Retry deadline was not persisted");
        store.complete(restoring.id);check(!store.load()&&!store.autoEnabled(true),"Completed restoration enabled automatic compression");
        qmc::fs::create_directory(folder/"second");
        store.save(request(folder/"library"));store.cancel();
        store.save(request(folder/"second"));store.cancel();
        check(store.cleanupRoots().size()==2,"Second cancellation lost earlier cleanup roots");
        store.cleanupComplete();
        store.save(request(folder/"library"));store.save(request(folder/"second"));
        check(store.cleanupRoots()==std::vector<qmc::fs::path>{qmc::fs::canonical(folder/"library")},"Replacing job lost abandoned library cleanup");
        store.cancel();store.cleanupComplete();
        {
            qmc::SerialExecutor control;
            std::promise<void> entered,release;auto released=release.get_future().share();
            auto waiting=control.post([&]{entered.set_value();released.wait();store.save(request(folder/"library"));});
            entered.get_future().wait();
            auto cancelledFuture=control.post([&]{store.cancelAndDisableAuto(config,{{"auto_compress",true}});});
            check(cancelledFuture.wait_for(std::chrono::milliseconds(1))==std::future_status::timeout,"Queued cancellation bypassed earlier durable command");
            release.set_value();waiting.get();cancelledFuture.get();
            check(!store.load()&&!store.autoEnabled(true),"Queued create/cancel resurrected the job");
            auto failedCommand=control.post([]{throw std::runtime_error("Injected control error");});
            rejects([&]{failedCommand.get();},"Control failure was not propagated");
            control.post([&]{store.setAuto(false);}).get();
            check(!store.autoEnabled(true),"Failed command stopped subsequent control work");
        }
        auto invalid = request(folder / "library"); invalid.options.bitrateKbps = 1;
        rejects([&] { store.save(invalid); }, "Invalid bitrate accepted");
        invalid = request(folder / "library"); invalid.options.minimumSaving = std::numeric_limits<double>::quiet_NaN();
        rejects([&] { store.save(invalid); }, "Invalid minimum saving accepted");
        auto bad = beforeFailure; bad["roots"] = Json::array({"../outside"});
        qmc::storage::writeJson(file, bad);
        rejects([&] { qmc::JobStore(file).load(); }, "Relative pending root accepted");
        check(read(file) == bad, "Invalid state must be retained for explicit cancellation");
        { std::ofstream output(file, std::ios::trunc); output << "{interrupted"; }
        rejects([&] { qmc::JobStore(file).load(); }, "Corrupt state must fail closed");
        store.cancel();
        check(!qmc::JobStore(file).load(), "Explicit cancellation must recover corrupt state safely");
        qmc::JobStore committedFailure(file, [](const auto& destination, const auto& data) {
            qmc::storage::writeJson(destination, data); throw std::runtime_error("post-commit directory sync failure");
        });
        rejects([&] { committedFailure.save(request(folder / "library")); }, "Postcommit failure must be surfaced");
        check(qmc::JobStore(file).load().has_value(), "Committed pending request must remain recoverable after write error");
        std::cout << "Persistent jobs tests passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
