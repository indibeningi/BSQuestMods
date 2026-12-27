#include "sync.hpp"
#include "sha1.hpp"
#include "storage.hpp"
#include "interop.hpp"
#include "runtime_policy.hpp"
#include "library_lock.hpp"
#include "task.hpp"
#include <future>
#include <miniz.h>
#include <iostream>
#include <fstream>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

using namespace qls;
namespace {
int checks = 0;
void check(bool ok, const char* message) { ++checks; if (!ok) throw std::runtime_error(message); }
template<class F> void rejects(F f, const char* message) { bool caught = false; try { f(); } catch (...) { caught = true; } check(caught, message); }
void text(const fs::path& file, const std::string& value) { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << value; }
void map(const fs::path& path, const std::string& data) {
    storage::writeJson((fs::create_directories(path), path / "Info.dat"),
        {{"_version", "2.0.0"}, {"_songFilename", "song.ogg"}, {"_difficultyBeatmapSets", Json::array({{{"_difficultyBeatmaps", Json::array({{{"_beatmapFilename", "Expert.dat"}}})}}})}});
    text(path / "Expert.dat", data); text(path / "song.ogg", "test-audio");
}
Options options(const fs::path& base) {
    Options o; o.state = base / "state"; o.roots = {base / "songs"}; o.playlistRoots = {base / "playlists"}; o.reserveBytes = 0;
    fs::create_directories(o.state); fs::create_directories(o.roots[0]); fs::create_directories(o.playlistRoots[0]); return o;
}
Json playlist(const std::string& hash) { return {{"playlistTitle", "Old"}, {"songs", Json::array({{{"hash", hash}}})}, {"customData", {{"syncURL", "https://example.com/list.bplist"}}}}; }
Json version(const std::string& hash, const std::string& state = "Published", const std::string& date = "2026-01-01T00:00:00Z") {
    return {{"hash", hash}, {"state", state}, {"createdAt", date}, {"downloadURL", "https://cdn.beatsaver.com/" + hash + ".zip"}};
}
// A server that writes each answer to a file. Requests come from several threads.
using Answer = std::function<void(const std::string&, const fs::path&, uint64_t, std::atomic_bool&)>;
Download serve(Answer answer) {
    static std::atomic_uint serial{0};
    auto mutex = std::make_shared<std::mutex>();
    return [answer, mutex](const std::string& url, Payload& body, uint64_t limit, std::atomic_bool& cancel) {
        if (url == "https://api.beatsaver.com/") throw HttpError(404, "only to know whether there is a connection");
        const auto file = fs::temp_directory_path() / ("qls-answer-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++serial));
        std::string data;
        {
            std::lock_guard guard(*mutex);
            struct Remove { fs::path path; ~Remove() { std::error_code ignored; fs::remove(path, ignored); } } remove{file};
            answer(url, file, limit, cancel); data = readText(file, UINT64_MAX);
        }
        if (cancel) throw std::runtime_error("Cancelled");
        body.expect(data.size()); body.write(data.data(), data.size());
    };
}
std::unique_ptr<Payload> payload(const fs::path& file) {
    const auto data = readText(file, UINT64_MAX);
    auto body = std::make_unique<Payload>(UINT64_MAX); body->expect(data.size()); body->write(data.data(), data.size()); return body;
}
uint64_t treeBytes(const fs::path& path) {
    uint64_t total = 0; std::error_code ignored;
    if (fs::exists(path)) for (const auto& item : fs::recursive_directory_iterator(path)) if (item.is_regular_file(ignored)) total += item.file_size(ignored);
    return total;
}
void zip(const fs::path& dir, const fs::path& output) {
    mz_zip_archive archive{}; check(mz_zip_writer_init_file(&archive, output.string().c_str(), 0), "zip init");
    for (const auto& item : fs::directory_iterator(dir)) check(mz_zip_writer_add_file(&archive, item.path().filename().string().c_str(), item.path().string().c_str(), nullptr, 0, MZ_BEST_SPEED), "zip add");
    check(mz_zip_writer_finalize_archive(&archive), "zip finalize"); mz_zip_writer_end(&archive);
}
void basic() {
    check(compressorAllowsMaintenance(Json(), Json()), "absent compressor state is idle");
    check(!compressorAllowsMaintenance({{"schema", 2}, {"state", "pending"}, {"auto_compress", false}}, Json()), "pending compressor blocks maintenance");
    check(!compressorAllowsMaintenance({{"schema", 1}, {"state", "completed"}}, {{"auto_compress", true}}), "legacy automatic compression blocks maintenance");
    check(compressorAllowsMaintenance({{"schema", 2}, {"state", "cancelled"}, {"auto_compress", false}}, {{"auto_compress", true}}), "authoritative cancellation overrides stale config");
    check(!compressorAllowsMaintenance({{"schema", 2}, {"state", "cancelled"}, {"cleanup_roots", Json::array({"/maps"})}}, Json()), "unfinished cleanup blocks maintenance");
    check(!compressorAllowsMaintenance({{"schema", 99}, {"state", "completed"}}, Json()), "unknown compressor schema fails closed");
    Sha1 hash; hash.add("abc", 3); check(hash.finish() == "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA1 known vector");
    auto old = playlist(std::string(40, 'a')); old["image"] = "old"; old["playlistDescription"] = "stale"; old["localExtension"] = 7;
    auto remote = playlist(std::string(40, 'b')); remote["playlistTitle"] = "New"; remote["image"] = "new";
    auto result = updatedPlaylist(old, remote, syncUrl(old));
    check(result["image"] == "new" && result["playlistTitle"] == "New" && result["songs"] == remote["songs"], "all remote metadata applied");
    check(!result.contains("playlistDescription") && result["localExtension"] == 7, "cleared remote metadata / extensions");
    check(syncUrl(result) == syncUrl(old), "sync source retained");
    rejects([&] { updatedPlaylist(old, Json{{"songs", Json::array()}}, syncUrl(old)); }, "invalid response rejected");
    check(!permittedUrl("http://example.com/x") && !permittedUrl("https://user@example.com/x") && !permittedUrl("https://example.com/\rfoo"), "URL rejection");
    check(permittedUrl("https://api.beatsaver.com/playlists/id/123/download"), "HTTPS URL accepted");
    auto versions = Json{{"versions", Json::array({version(std::string(40, 'a')), version(std::string(40, 'b'), "Uploaded", "2026-02-01")})}};
    check(publishedVersion(versions)["hash"] == std::string(40, 'a'), "unpublished version never selected");
}
void recovery(const fs::path& base) {
    for (const auto* crash : {"journal", "moving", "installed", "playlist", "done"}) {
        auto o = options(base / crash); auto original = o.roots[0] / "old"; map(original, "old");
        const auto work = o.roots[0].parent_path() / ".quest-library-sync-songs";
        auto stage = work / "stage-1-1", dest = o.roots[0] / "new";
        map(stage, "new"); auto before = playlist(mapHash(original)), after = playlist(mapHash(stage));
        auto list = o.playlistRoots[0] / "list.bplist"; storage::writeJson(list, before);
        Json tx{{"schema", 1}, {"id", "100-1"},
            {"installs", Json::array({{{"stage", stage.string()}, {"path", dest.string()}, {"hash", mapHash(stage)}, {"fingerprint", treeHash(stage)}}})},
            {"playlists", Json::array({playlistEdit(list, before, after)})},
            {"retires", Json::array()}}; // 0.5 journals have it
        o.boundary = [crash](const auto& point) { if (point == crash) throw std::runtime_error("simulated process stop"); };
        rejects([&] { commit(o, tx); }, "boundary stop"); o.boundary = {};
        if (std::string(crash) == "journal") fs::create_directory(dest); // interrupted before the first file
        recover(o); recover(o);
        check(completeMap(dest) && completeMap(original) && !fs::exists(stage), "map commit recovered, replaced revision untouched");
        check(Json::parse(readText(list)) == after && !fs::exists(o.state / "active.json"), "playlist commit recovered idempotently");
        check(Json::parse(readText(o.state / "playlist-backups/list.bplist")) == before, "previous playlist kept once");
        check(!leftovers(o), "nothing left to clean");
    }
}
void conflicts(const fs::path& base) {
    auto o = options(base); auto list = o.playlistRoots[0] / "a.bplist", other = o.playlistRoots[0] / "b.bplist";
    auto before = playlist(std::string(40, 'a')), after = playlist(std::string(40, 'b'));
    storage::writeJson(list, before); storage::writeJson(other, before);
    Json tx{{"schema", 1}, {"id", "200-1"}, {"installs", Json::array()}, {"playlists", Json::array({playlistEdit(list, before, after), playlistEdit(other, before, after)})}};
    o.boundary = [](auto point) { if (point == "journal") throw std::runtime_error("stop"); };
    rejects([&] { commit(o, tx); }, "journal stop"); o.boundary = {};
    auto user = before; user["playlistTitle"] = "User edit"; storage::writeJson(list, user);
    recover(o);
    check(Json::parse(readText(list)) == user && Json::parse(readText(other)) == after, "edit made meanwhile kept, the rest finished");
    check(!fs::exists(o.state / "active.json"), "a conflict does not block later runs");
    tx["playlists"][0]["path"] = (base.parent_path() / "escape.json").string();
    auto clean = options(base / "clean"); rejects([&] { commit(clean, tx); }, "path escape rejected before journal");
    check(!fs::exists(clean.state / "active.json"), "rejected plan leaves no journal");
}
void integration(const fs::path& base) {
    auto o = options(base); auto a = o.roots[0] / "old"; map(a, "old"); auto hashA = mapHash(a);
    auto b = base / "server-map"; map(b, "new"); text(b / "song.ogg", "new revision audio");
    auto hashB = mapHash(b); auto archive = base / "map.zip"; zip(b, archive);
    auto removed = o.roots[0] / "removed"; map(removed, "removed"); auto hashRemoved = mapHash(removed);
    auto list = o.playlistRoots[0] / "test.bplist"; auto owned = playlist(hashA); owned.erase("customData"); storage::writeJson(list, owned);
    std::atomic_bool cancel{false}; auto progress = [](std::string) {};
    Download api = serve([&](const auto& url, const auto& output, uint64_t, auto&) {
        if (url.ends_with(hashRemoved)) throw HttpError(404, "removed");
        if (url.ends_with(".zip")) { fs::copy_file(archive, output); return; }
        storage::writeJson(output, {{"id", "abc"}, {"versions", Json::array({version(hashA, "Uploaded", "2025-01-01T00:00:00Z"), version(hashB)})}});
    });
    auto report = run(o, false, cancel, api, progress);
    check(report["updated_maps"] == 1 && report["preserved_unavailable"] == 1 && report["errors"].empty(), "update / removed-map report");
    check(fs::exists(a) && applyRetirements(o.state) == 1, "replaced revision deleted at the next start");
    check(fs::exists(removed) && !fs::exists(a) && fs::exists(o.roots[0] / ("QLS-" + hashB)), "unavailable map preserved and update active");
    check(Json::parse(readText(list))["songs"][0]["hash"] == hashB, "references follow new hash");
    // Duplicate by BeatSaver hash with changed audio must stay. Exact duplicate is archived.
    auto installed = o.roots[0] / ("QLS-" + hashB);
    check(readText(installed / "song.ogg") == "new revision audio", "map revision replaces audio with the same validated version");
    fs::copy(installed, o.roots[0] / "duplicate", fs::copy_options::recursive);
    fs::copy(installed, o.roots[0] / "different-audio", fs::copy_options::recursive); text(o.roots[0] / "different-audio/song.ogg", "modified");
    report = run(o, false, cancel, api, progress);
    check(report["removed_duplicates"] == 1 && applyRetirements(o.state) == 1 && fs::exists(o.roots[0] / "different-audio"), "only exact trees deduplicated");
    check(fs::exists(installed) != fs::exists(o.roots[0] / "duplicate"), "one of the two copies stays");
    installed = fs::exists(installed) ? installed : o.roots[0] / "duplicate";
    storage::writeJson(list, playlist(hashB));
    auto remote = playlist(hashB); remote["playlistTitle"] = "Remote title"; remote["playlistDescription"] = "Fresh"; remote["image"] = "new-cover";
    Download playlists = serve([&](const auto& url, const auto& output, uint64_t, auto&) { check(url == "https://example.com/list.bplist", "sync URL followed"); storage::writeJson(output, remote); });
    report = run(o, true, cancel, playlists, progress);
    auto changed = Json::parse(readText(list));
    check(report["updated_playlists"] == 1 && changed["image"] == "new-cover" && changed["playlistDescription"] == "Fresh", "playlist full sync");
    Download offline = serve([](const auto&, const auto&, uint64_t, auto&) { throw std::runtime_error("offline"); });
    report = run(o, true, cancel, offline, progress);
    check(!report["errors"].empty() && Json::parse(readText(list)) == changed, "network failure retains playlist");
    auto bad = base / "bad-stage"; rejects([&] { extractMap(*payload(archive), bad, hashA, UINT64_MAX, cancel); }, "wrong hash rejected");
    auto noSpace = base / "space-stage"; rejects([&] { extractMap(*payload(archive), noSpace, hashB, 100, cancel); }, "disk reserve enforced"); check(!fs::exists(noSpace), "nothing written without room");
}
void edgeCases(const fs::path& base) {
    auto o = options(base); auto source = base / "server-map"; map(source, "missing-map");
    auto hash = mapHash(source); auto archive = base / "server.zip"; zip(source, archive);
    auto list = o.playlistRoots[0] / "synced.bplist"; auto original = playlist(std::string(40, 'a'));
    storage::writeJson(list, original);
    auto local = original; local.erase("customData"); storage::writeJson(o.playlistRoots[0] / "local.bplist", local);
    auto remote = playlist(hash); remote["songs"][0].erase("hash"); remote["songs"][0]["key"] = "abc";
    text(o.state / "download-12345-1", "partial download left by killed process");
    text(o.state / "download-not-owned", "keep this unrelated file");
    std::atomic_bool cancel{false};
    Download download = serve([&](const auto& url, const auto& output, uint64_t, auto&) {
        if (url.ends_with("list.bplist")) storage::writeJson(output, remote);
        else if (url.ends_with(".zip")) fs::copy_file(archive, output);
        else storage::writeJson(output, {{"id", "abc"}, {"versions", Json::array({version(hash)})}});
    });
    auto report = run(o, true, cancel, download, [](std::string) {});
    check(!fs::exists(o.state / "download-12345-1") && readText(o.state / "download-not-owned") == "keep this unrelated file", "orphan downloads reclaimed without touching unrelated files");
    check(report["installed_maps"] == 1 && report["local_playlists"] == 1 && report["errors"].empty(), "missing song downloaded / local playlist untouched");
    check(Json::parse(readText(list))["songs"][0]["hash"] == hash, "key-only playlist resolved to loadable hash");
    check(Json::parse(readText(o.playlistRoots[0] / "local.bplist")) == local, "local metadata preserved");
    auto saved = readText(list);
    Download removed = serve([](const auto&, const auto&, uint64_t, auto&) { throw HttpError(410, "gone"); });
    report = run(o, true, cancel, removed, [](std::string) {});
    check(report["preserved_unavailable"] == 1 && readText(list) == saved, "removed playlist untouched");
    cancel = true; rejects([&] { run(o, true, cancel, download, [](std::string) {}); }, "cancel interrupts scan");
    check(readText(list) == saved, "cancel preserves committed playlist"); cancel = false;
    auto malicious = base / "traversal.zip";
    mz_zip_archive z{}; check(mz_zip_writer_init_file(&z, malicious.string().c_str(), 0), "bad zip init");
    check(mz_zip_writer_add_mem(&z, "../escape.txt", "escape", 6, MZ_BEST_SPEED), "bad zip entry");
    mz_zip_writer_finalize_archive(&z); mz_zip_writer_end(&z);
    rejects([&] { extractMap(*payload(malicious), base / "extract-bad", hash, UINT64_MAX, cancel); }, "ZIP traversal blocked");
    check(!fs::exists(base / "escape.txt"), "no file escaped staging");
    // A local newer draft must not be downgraded to an older published map.
    Download older = serve([&](const auto&, const auto& output, uint64_t, auto&) {
        storage::writeJson(output, {{"versions", Json::array({version(hash, "Uploaded", "2026-02-01"), version(std::string(40, 'f'), "Published", "2026-01-01")})}});
    });
    report = run(o, false, cancel, older, [](std::string) {});
    check(report["updated_maps"] == 0 && fs::exists(o.roots[0] / ("QLS-" + hash)), "newer local draft retained");
}
void runtimeRegressions(const fs::path& base) {
    bool playBlocked = true, sleepHeld = true, busy = true, leaseHeld = true;
    std::promise<void> promise; promise.set_exception(std::make_exception_ptr(std::runtime_error("SongCore refresh failed")));
    auto future = promise.get_future().share();
    auto error = finishMaintenance({[&] { future.get(); },
        [] { throw std::runtime_error("pending.json write failed"); },
        [&] { sleepHeld = false; }, [&] { playBlocked = false; }, [&] { busy = false; leaseHeld = false; }});
    check(!playBlocked && !busy && !sleepHeld && !leaseHeld, "reload/persistence exception cannot strand own Play lock");
    check(error.find("SongCore") != std::string::npos && error.find("pending.json") != std::string::npos, "all finalization errors retained");
    playBlocked = true;
    error = finishMaintenance({[] { throw 17; }, [&] { playBlocked = false; }});
    check(!playBlocked && !error.empty(), "unknown cleanup exception still releases Play");
    check(!needsStartupRecovery(true, false), "stale pending after crash never replays whole job");
    check(needsStartupRecovery(false, true), "journal recovered without pending flag");
    check(mapBatch({"c", "a", "b"}, "", 2) == std::vector<std::string>({"a", "b"}), "bounded daemon batch");
    check(mapBatch({"a", "b", "c"}, "b", 2) == std::vector<std::string>({"c", "a"}), "daemon wraps fairly");
    check(mapBatch({"a", "c", "d"}, "b", 2) == std::vector<std::string>({"c", "d"}), "cursor survives deleted map");
    check(mapBatch({}, "c", 2).empty(), "empty library is idle");
    auto lockFile = (std::getenv("QLS_TEST_LOCK_ROOT") ? fs::path(std::getenv("QLS_TEST_LOCK_ROOT")) : base) / "mutation.lock";
    auto first = tryLibraryMutation(lockFile);
    check(bool(first) && !tryLibraryMutation(lockFile), "independent descriptors exclude simultaneous managers");
    first.reset();
    check(bool(tryLibraryMutation(lockFile)) && fs::exists(lockFile), "lease releases without deleting permanent inode");
}
void verificationAndDaemon(const fs::path& base) {
    auto o = options(base); auto a = o.roots[0] / "old"; map(a, "old");
    auto oldHash = mapHash(a), fingerprint = treeHash(a);
    fs::copy(a, o.roots[0] / "duplicate", fs::copy_options::recursive);
    auto list = o.playlistRoots[0] / "test.bplist"; storage::writeJson(list, playlist(oldHash));
    const auto before = readText(list);
    std::atomic_bool cancel{false}; int zipRequests = 0, mutationCalls = 0;
    Download api = serve([&](const auto& url, const auto& output, uint64_t, auto&) {
        if (url.ends_with(".zip")) { ++zipRequests; throw std::runtime_error("verification must never download archive"); }
        storage::writeJson(output, {{"versions", Json::array({version(oldHash, "Uploaded", "2025-01-01"), version(std::string(40, 'f'))})}});
    });
    o.verifyOnly = true; o.beforeMutation = [&] { ++mutationCalls; };
    auto report = run(o, false, cancel, api, [](auto) {});
    check(report["available_updates"] == 1 && report["exact_duplicates"] == 1 && report["checked_maps"] == 1, "verify reports update and exact duplicate");
    check(zipRequests == 0 && mutationCalls == 0 && report["errors"].empty(), "verify never requests write gate or ZIP");
    check(treeHash(a) == fingerprint && fs::exists(o.roots[0] / "duplicate") && readText(list) == before, "verification preserves all map/audio/playlist bytes");
    // Verification must not silently apply a pending transaction.
    storage::writeJson(o.state / "active.json", {{"schema", 1}});
    rejects([&] { run(o, false, cancel, api, [](auto) {}); }, "verification refuses recovery mutation");
    check(fs::exists(o.state / "active.json") && mutationCalls == 0, "verification preserves journal for explicit recovery");
    fs::remove(o.state / "active.json");
    // Every batch uses production lookup and a persisted cursor, including 404s.
    map(o.roots[0] / "second", "second"); map(o.roots[0] / "third", "third");
    o.verifyOnly = false; o.mapLimit = 1;
    std::vector<std::string> visited;
    auto cursorFile = o.state / "cursor.json";
    o.checkedHash = [&](const auto& hash) { storage::writeJson(cursorFile, {{"after_hash", hash}}); visited.push_back(hash); };
    Download absent = serve([](const auto&, const auto&, uint64_t, auto&) { throw HttpError(404, "removed"); });
    for (int i = 0; i < 4; ++i) {
        if (fs::exists(cursorFile)) o.afterHash = Json::parse(readText(cursorFile)).at("after_hash");
        report = run(o, false, cancel, absent, [](auto) {});
        check(report["checked_maps"] == 1 && report["errors"].empty(), "daemon limits remote queries each pass");
    }
    check(visited[0] != visited[1] && visited[1] != visited[2] && visited[0] != visited[2] && visited[3] == visited[0], "daemon persisted traversal avoids starvation and retries removed maps later");
    // Denied mutation gate must leave no durable transaction or partial replacement.
    o.mapLimit = 0; o.checkedHash = {}; o.beforeMutation = [] { throw std::runtime_error("Gameplay active"); };
    auto tx = Json{{"schema", 1}, {"id", "999-1"}, {"installs", Json::array()}, {"retires", Json::array()},
        {"playlists", Json::array({playlistEdit(list, playlist(oldHash), playlist(std::string(40, 'f')))})}};
    rejects([&] { commit(o, tx); }, "gameplay gate denies transaction");
    check(!fs::exists(o.state / "active.json") && readText(list) == before, "denied gate precedes journal and all changes");
}

void durableTasks(const fs::path& base) {
    auto o = options(base); auto old = o.roots[0]/"old"; map(old,"old"); auto hashOld = mapHash(old);
    auto server = base/"server"; map(server,"new"); text(server/"song.ogg","new audio"); auto hashNew = mapHash(server);
    auto archive=base/"new.zip"; zip(server,archive);
    auto list=o.playlistRoots[0]/"a.bplist"; storage::writeJson(list,playlist(hashOld));
    auto remote=playlist(hashNew); remote["playlistTitle"]="Fresh";
    bool mayApply=false; int gates=0,requests=0,zips=0,installs=0; std::atomic_bool stop{false};
    o.beforeMutation=[&]{++gates;if(!mayApply){stop=true;throw std::runtime_error("Cancelled at the gate");}};o.installed=[&](const auto&,long long,long long){++installs;};
    auto progress=[](auto){};
    Download api=serve([&](const auto& url,const auto& file,uint64_t,auto&){
        ++requests;
        if(url.ends_with(".zip")){++zips;fs::copy_file(archive,file);}
        else if(url.ends_with(".bplist"))storage::writeJson(file,remote);
        else storage::writeJson(file,{{"versions",Json::array({version(hashOld,"Uploaded","2025-01-01"),version(hashNew)})}});
    });
    auto task=Task::create(o,"both");
    rejects([&]{Task::create(o,"maps");},"cannot overwrite pending user task");
    rejects([&]{task->pass(stop,api,progress);},"stopping at the gate ends the pass");
    check(task->pending() && task->doneCount()==0,"an interrupted change stays pending");
    check(fs::exists(old) && !fs::exists(o.roots[0]/("QLS-"+hashNew)) && Json::parse(readText(list))["playlistTitle"]=="Old","refused gate leaves maps and playlists untouched");
    mayApply=true; stop=false;
    auto resumed=std::make_shared<Task>(o); resumed->pass(stop,api,progress);
    check(!resumed->pending() && resumed->snapshot()["status"]=="completed","combined task completes in a single pass");
    check(zips==2 && installs==1 && resumed->snapshot()["installed"]==1,"one ZIP serves playlist and map work, asked again only because it was stopped before storing it");
    check(applyRetirements(o.state)==1 && !fs::exists(old) && readText(o.roots[0]/("QLS-"+hashNew)/"song.ogg")=="new audio","whole new map/audio revision installed");
    check(Json::parse(readText(list))["playlistTitle"]=="Fresh" && Json::parse(readText(list))["songs"][0]["hash"]==hashNew,"combined playlists and maps consistent");
    auto next=Task::create(o,"maps"); next->cancel();
    Task afterCancel(o);check(!afterCancel.pending() && afterCancel.snapshot()["status"]=="cancelled","cancellation is durable across reconstruction");
    rejects([&]{afterCancel.pass(stop,api,progress);},"cancelled task never resumes itself");
    next=Task::create(o,"maps");auto changed=o;changed.roots={base/"different-root"};fs::create_directories(changed.roots[0]);
    rejects([&]{Task wrong(changed);},"resume rejects changed library roots");
    check(pendingTask(o) && !pendingTask(changed) && Task::create(changed,"maps")->pending(),"a task for other folders does not block new ones");
}
void taskRetries(const fs::path& base) {
    auto o=options(base); auto a=o.roots[0]/"a",b=o.roots[0]/"b";map(a,"one");map(b,"two");
    auto server=base/"server";map(server,"three");auto archive=base/"three.zip";zip(server,archive);
    auto ha=mapHash(a),hb=mapHash(b),hn=mapHash(server);int aCalls=0,bCalls=0;bool online=false;
    std::atomic_bool stop{false};auto task=Task::create(o,"maps");
    Download api=serve([&](const auto& url,const auto& output,uint64_t,auto&){
        if(url.ends_with(".zip")){fs::copy_file(archive,output);return;}
        if(url.find(',')!=std::string::npos)throw std::runtime_error("batch unavailable");
        if(url.ends_with(ha)){++aCalls;storage::writeJson(output,{{"versions",Json::array({version(ha)})}});return;}
        ++bCalls;if(!online)throw std::runtime_error("offline");
        storage::writeJson(output,{{"versions",Json::array({version(hb,"Uploaded","2025-01-01"),version(hn)})}});
    });
    task->pass(stop,api,[](auto){});
    check(task->pending() && task->doneCount()==1,"transient failure remains pending rather than completed");
    auto firstA=aCalls; online=true;Task resumed(o);resumed.pass(stop,api,[](auto){});
    check(aCalls==firstA && bCalls==2,"retry only repeats unfinished item after restart");
    check(!resumed.pending() && applyRetirements(o.state)==1 && fs::exists(a) && !fs::exists(b) && fs::exists(o.roots[0]/("QLS-"+hn)),"retry finishes the update");
}
// Info.dat moves last whatever its spelling, and an install that can no longer
// be completed does not block every later run.
void publishing(const fs::path& base) {
    auto o=options(base);const auto work=base/".quest-library-sync-songs";
    auto make=[&](const char* name){
        auto stage=work/(std::string("stage-")+name);map(stage,name);
        fs::rename(stage/"Info.dat",stage/"info.tmp");fs::rename(stage/"info.tmp",stage/"info.dat");
        return stage;
    };
    auto tx=[&](const fs::path& stage,const std::string& id){
        return Json{{"schema",1},{"id",id},{"playlists",Json::array()},{"retires",Json::array()},
            {"installs",Json::array({{{"stage",stage.string()},{"path",(o.roots[0]/("QLS-"+mapHash(stage))).string()},{"hash",mapHash(stage)},{"fingerprint",treeHash(stage)}}})}};
    };
    auto stage=make("lower");auto change=tx(stage,"300-1");const fs::path dest=change["installs"][0]["path"].get<std::string>();
    commit(o,change);
    check(mapHash(dest)==change["installs"][0]["hash"].get<std::string>() && !fs::exists(stage),"lowercase info.dat map published");
    stage=make("broken");change=tx(stage,"300-2");const fs::path half=change["installs"][0]["path"].get<std::string>();
    o.boundary=[](const auto& point){if(point=="moving")throw std::runtime_error("stop");};
    rejects([&]{commit(o,change);},"stop while moving");o.boundary={};
    check(!fs::exists(half/"info.dat"),"a half moved folder is not yet a map");
    fs::remove(stage/"info.dat");
    recover(o);
    check(!fs::exists(half) && !fs::exists(stage) && !fs::exists(o.state/"active.json"),"hopeless install discarded instead of blocking");
}
// While the game runs nothing that is loaded may disappear, and a synced
// playlist keeps the revision its source asks for.
void backgroundUpdates(const fs::path& base) {
    auto o=options(base);
    auto loose=o.roots[0]/"loose",pinned=o.roots[0]/"pinned";map(loose,"loose-old");map(pinned,"pinned-old");
    const auto looseOld=mapHash(loose),pinnedOld=mapHash(pinned);
    auto server=base/"server";map(server,"newer");auto archive=base/"newer.zip";zip(server,archive);const auto newer=mapHash(server);
    auto own=playlist(looseOld);own.erase("customData");storage::writeJson(o.playlistRoots[0]/"own.bplist",own);
    storage::writeJson(o.playlistRoots[0]/"synced.bplist",playlist(pinnedOld));
    int zips=0,pauses=0;std::atomic_bool stop{false};o.pause=[&]{++pauses;};
    Download api=serve([&](const auto& url,const auto& output,uint64_t,auto&){
        if(url.ends_with(".zip")){++zips;fs::copy_file(archive,output);return;}
        if(url.find(',')!=std::string::npos)throw std::runtime_error("no batch");
        const auto hash=url.substr(url.size()-40);
        storage::writeJson(output,{{"versions",Json::array({version(hash,"Uploaded","2025-01-01"),version(newer)})}});
    });
    auto report=run(o,false,stop,api,[](auto){});
    check(report["errors"].empty() && pauses>0,"background update offers pause points");
    check(fs::exists(loose) && fs::exists(pinned) && fs::exists(o.roots[0]/("QLS-"+newer)),"new revision installed while the old ones stay loadable");
    check(Json::parse(readText(o.playlistRoots[0]/"own.bplist"))["songs"][0]["hash"]==newer,"local playlist follows the new revision");
    check(Json::parse(readText(o.playlistRoots[0]/"synced.bplist"))["songs"][0]["hash"]==pinnedOld,"synced playlist keeps its pinned revision");
    check(applyRetirements(o.state)==1 && !fs::exists(loose) && fs::exists(pinned),"only the replaced revision is deleted at the next start");
    check(!fs::exists(base/".quest-library-sync-songs"),"replaced revision leaves nothing behind");
    check(applyRetirements(o.state)==0,"the queue is consumed");
    // A map changed after it was queued is kept.
    auto again=o.roots[0]/"again";map(again,"again-old");
    report=run(o,false,stop,api,[](auto){});text(again/"song.ogg","edited by hand afterwards");
    check(applyRetirements(o.state)==0 && fs::exists(again),"a map edited after queuing survives");
}
// A song BeatSaver stopped serving used to keep the whole task retrying forever,
// with every other playlist prepared and never applied.
void unavailableSongs(const fs::path& base) {
    auto o=options(base); auto x=o.roots[0]/"x";map(x,"have");auto hx=mapHash(x);
    auto server=base/"server";map(server,"fresh");auto archive=base/"fresh.zip";zip(server,archive);auto hz=mapHash(server);
    const std::string gone(40,'e'),other(40,'f');
    auto list=[&](const char* name,const std::string& hash){
        auto value=playlist(hash);value["customData"]["syncURL"]="https://example.com/"+std::string(name);
        storage::writeJson(o.playlistRoots[0]/name,value);return value;
    };
    list("one.bplist",hx);list("two.bplist",hx);list("key.bplist",hx);
    int batches=0,singles=0,gates=0;o.beforeMutation=[&]{++gates;};
    Download api=serve([&](const auto& url,const auto& output,uint64_t,auto&){
        auto songs=[&](Json values){auto remote=playlist(hx);remote["playlistTitle"]="Fresh";remote["songs"]=std::move(values);storage::writeJson(output,remote);};
        if(url.ends_with("one.bplist"))songs(Json::array({{{"hash",hx}},{{"hash",gone}},{{"hash",hz}}}));
        else if(url.ends_with("two.bplist"))songs(Json::array({{{"hash",hz}}}));
        else if(url.ends_with("key.bplist"))songs(Json::array({{{"key","dead"}}}));
        else if(url.ends_with(".zip"))fs::copy_file(archive,output);
        else if(url.find(',')!=std::string::npos){++batches;Json both;both[gone]={{"versions",Json::array({version(other)})}};both[hz]={{"versions",Json::array({version(hz)})}};storage::writeJson(output,both);}
        else if(url.ends_with("dead"))throw HttpError(404,"gone");
        else {++singles;throw std::runtime_error("expected a batched lookup");}
    });
    std::atomic_bool stop{false};auto task=Task::create(o,"playlists");
    task->pass(stop,api,[](auto){});
    check(batches==1 && singles==0,"unavailable songs never block the task; lookups are batched");
    auto done=task->snapshot();
    check(!task->pending() && done["status"]=="completed" && gates>0 && done["installed"]==1,"the rest of the task is applied");
    check(Json::parse(readText(o.playlistRoots[0]/"one.bplist"))["songs"].size()==3,"unavailable song stays listed");
    check(fs::exists(o.roots[0]/("QLS-"+hz)),"missing song installed");
    check(describeProgress(done).find("Skipped: 1")!=std::string::npos,"unresolvable key-only playlist is skipped, not retried");
    check(Json::parse(readText(o.playlistRoots[0]/"key.bplist"))["playlistTitle"]=="Old","skipped playlist preserved");
}
void compressedMaps(const fs::path& base) {
    map(base/"plain","chart"); const auto expected=mapHash(base/"plain");
    map(base/"packed","chart"); text(base/"packed/Expert.dat",std::string("\x28\xB5\x2F\xFD",4)+"packed");
    rejects([&]{mapHash(base/"packed");},"compressed map without reader is not hashed wrongly");
    setCompressedMapReader([](const fs::path&)->std::optional<std::string>{return std::string("chart");});
    check(mapHash(base/"packed")==expected,"compressed map keeps its original hash");
    setCompressedMapReader(nullptr);
}
void generatedPreviews(const fs::path& base) {
    map(base/"map","chart"); const auto before=treeHash(base/"map"), identity=mapHash(base/"map");
    text(base/"map/qmc-preview-0123.ogg","generated");
    check(treeHash(base/"map")==before && mapHash(base/"map")==identity,"generated preview is not map content");
    text(base/"map/other.ogg","real");
    check(treeHash(base/"map")!=before,"other files still count");
}
void boundedAttempts(const fs::path& base) {
    auto o=options(base);map(o.roots[0]/"same","same");
    storage::writeJson(o.playlistRoots[0]/"bad.bplist",playlist(std::string(40,'a')));
    int gates=0;o.beforeMutation=[&]{++gates;};std::atomic_bool stop{false};
    Download broken=serve([](const auto&,const auto& output,uint64_t,auto&){text(output,"<html>not a playlist</html>");});
    auto task=Task::create(o,"playlists");
    for(int i=0;i<7;++i)task->pass(stop,broken,[](auto){});
    check(task->pending() && task->doneCount()==0,"transient failures are retried");
    task->pass(stop,broken,[](auto){});
    check(!task->pending() && gates==0 && describeProgress(task->snapshot()).find("Skipped: 1")!=std::string::npos,"permanently failing item ends the task after a bounded number of tries");
}
void archives(const fs::path& base) {
    auto source=base/"source";map(source,"nested");text(source/"sub/extra.bin",std::string(100000,'x'));
    const auto hash=mapHash(source);auto path=base/"nested.zip";
    fs::create_directories(base);
    mz_zip_archive z{};check(mz_zip_writer_init_file(&z,path.string().c_str(),0),"zip init");
    for(const auto& item:fs::recursive_directory_iterator(source))if(item.is_regular_file())
        check(mz_zip_writer_add_file(&z,item.path().lexically_relative(source).generic_string().c_str(),item.path().string().c_str(),nullptr,0,MZ_NO_COMPRESSION),"zip add");
    check(mz_zip_writer_finalize_archive(&z),"zip finalize");mz_zip_writer_end(&z);
    std::atomic_bool stop{false};auto out=base/"out";
    const auto fingerprint=extractMap(*payload(path),out,hash,UINT64_MAX,stop);
    check(fingerprint==treeHash(out) && fingerprint==treeHash(source),"fingerprint computed while extracting matches the tree");
    rejects([&]{extractMap(*payload(path),base/"wrong",std::string(40,'a'),UINT64_MAX,stop);},"wrong hash rejected");
    auto bytes=readText(path);bytes[bytes.find(std::string(64,'x'))+32]^=0x55;text(base/"damaged.zip",bytes);
    rejects([&]{extractMap(*payload(base/"damaged.zip"),base/"damaged",hash,UINT64_MAX,stop);},"damaged archives rejected");
}

// A BeatSaver of made-up maps, with one zip each.
struct Server {
    fs::path base; std::map<std::string, fs::path> zips; Json details = Json::object(), lists = Json::object();
    std::map<std::string, int> requests; std::chrono::milliseconds delay{0};
    explicit Server(const fs::path& path) : base(path) { fs::create_directories(base); }
    std::string add(const std::string& name, size_t bytes, const std::string& replaces = "") {
        const auto source = base / name; map(source, name);
        std::string noise(bytes, '\0'); uint32_t seed = static_cast<uint32_t>(std::hash<std::string>{}(name)) | 1;
        for (auto& c : noise) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; c = static_cast<char>(seed); }
        text(source / "song.ogg", noise);
        const auto hash = mapHash(source); zips[hash] = base / (name + ".zip"); zip(source, zips[hash]);
        auto versions = Json::array({version(hash, "Published", replaces.empty() ? "2025-01-01T00:00:00Z" : "2026-01-01T00:00:00Z")});
        if (!replaces.empty()) versions.push_back(version(replaces, "Uploaded", "2025-01-01T00:00:00Z"));
        details[hash] = {{"id", name}, {"versions", versions}}; if (!replaces.empty()) details[replaces] = details[hash];
        return hash;
    }
    Json songs(const std::string& url, const std::vector<std::string>& hashes) {
        Json list{{"playlistTitle", "Remote"}, {"songs", Json::array()}, {"customData", {{"syncURL", url}}}};
        for (const auto& hash : hashes) list["songs"].push_back({{"hash", hash}});
        lists[url] = list; return list;
    }
    Download download() {
        return [this](const std::string& url, Payload& body, uint64_t, std::atomic_bool& cancel) {
            static std::mutex mutex;
            std::string data;
            {
                std::lock_guard guard(mutex); ++requests[url];
                if (lists.contains(url)) data = lists[url].dump();
                else if (url.ends_with(".zip")) data = readText(zips.at(url.substr(url.size() - 44, 40)), UINT64_MAX);
                else if (url.starts_with("https://api.beatsaver.com/maps/hash/")) {
                    const auto names = url.substr(36); Json answer = Json::object();
                    for (size_t i = 0; i < names.size(); i += 41) if (details.contains(names.substr(i, 40))) answer[names.substr(i, 40)] = details[names.substr(i, 40)];
                    if (names.size() == 40 && !answer.contains(names)) throw HttpError(404, "gone");
                    data = (names.size() == 40 ? answer[names] : answer).dump();
                } else throw std::runtime_error("no such host");
            }
            body.expect(data.size());
            if (url.ends_with(".zip")) std::this_thread::sleep_for(delay);
            if (cancel) throw std::runtime_error("Cancelled");
            body.write(data.data(), data.size());
        };
    }
    int zipRequests() const { int total = 0; for (const auto& [url, count] : requests) if (url.ends_with(".zip")) total += count; return total; }
};
int installedMaps(const Options& o) { int count = 0; for (const auto& item : fs::directory_iterator(o.roots[0])) count += completeMap(item.path()); return count; }
// What this mod keeps besides the library itself.
uint64_t ownBytes(const fs::path& base, const Options& o) { return treeBytes(o.state) + treeBytes(base / ".quest-library-sync-songs"); }
void littleSpace(const fs::path& base) {
    constexpr uint64_t size = 200000;
    auto o = options(base / "device"); Server server(base / "server");
    std::vector<std::string> hashes; for (int i = 0; i < 40; ++i) hashes.push_back(server.add("m" + std::to_string(i), size));
    const std::string url = "https://example.com/big.bplist";
    auto list = o.playlistRoots[0] / "big.bplist"; storage::writeJson(list, server.songs(url, {}));
    server.songs(url, hashes);
    uint64_t capacity = 12 * size; o.reserveBytes = 2 * size;
    std::mutex measuring;
    o.freeSpace = [&](const fs::path&) { std::lock_guard guard(measuring); uint64_t used = 0; try { used = treeBytes(base / "device"); } catch (...) { return uint64_t(0); } return capacity > used ? capacity - used : 0; };
    uint64_t least = UINT64_MAX, most = 0;
    o.boundary = [&](const auto&) { least = std::min(least, o.freeSpace({})); most = std::max(most, ownBytes(base / "device", o)); };
    std::atomic_bool stop{false}; auto task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
    const int fitted = installedMaps(o);
    check(!task->pending() && fitted >= 8 && fitted <= 10, "what fits is installed and the task ends");
    check(postponedItems(task->snapshot(), "space") == 1 && describeProgress(task->snapshot()).find("No space: 1") != std::string::npos, "the panel says what did not fit");
    check(least >= o.reserveBytes, "the reserve is never used");
    check(most < size * 3 / 2, "at most one expanded map outside the library");
    check(server.zipRequests() < fitted + 20, "it does not keep asking for what cannot fit");
    check(Json::parse(readText(list))["songs"].size() == 40, "the playlist is updated and lists what is missing");
    capacity = 100 * size; most = 0;
    task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
    check(!task->pending() && installedMaps(o) == 40 && postponedItems(task->snapshot(), "space") == 0, "the next run installs the rest");
    check(most < size * 3 / 2, "forty maps never need more than one outside the library");
    check(!leftovers(o) && !fs::exists(base / "device/.quest-library-sync-songs"), "no work folder left");
    // A disk without a single free byte.
    const auto extra = server.add("extra", size); hashes.push_back(extra); server.songs(url, hashes); capacity = 0;
    const auto before = server.zipRequests();
    task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
    check(!task->pending() && server.zipRequests() == before && installedMaps(o) == 40, "a full disk ends the task without downloading");
}
// Old and new revisions share the disk only up to the limit, whatever the size of the library.
void replacedRevisions(const fs::path& base) {
    constexpr uint64_t size = 100000; constexpr int count = 12;
    auto o = options(base / "device"); Server server(base / "server"); o.retireBytes = size * 7 / 2;
    std::vector<std::string> old, updated;
    for (int i = 0; i < count; ++i) {
        const auto name = "old" + std::to_string(i); old.push_back(server.add(name, size));
        fs::copy(server.base / name, o.roots[0] / name, fs::copy_options::recursive);
        updated.push_back(server.add("new" + std::to_string(i), size, old.back()));
    }
    // Some reach their new revision through a synced playlist, others by the map check.
    const std::string url = "https://example.com/some.bplist";
    const auto list = o.playlistRoots[0] / "some.bplist"; storage::writeJson(list, server.songs(url, {old[0], old[1], old[2], old[3], old[4]}));
    server.songs(url, {updated[0], updated[1], updated[2], updated[3], updated[4]});
    uint64_t most = 0; const auto start = treeBytes(o.roots[0]);
    o.boundary = [&](const auto&) { most = std::max(most, treeBytes(o.roots[0]) + treeBytes(base / "device/.quest-library-sync-songs")); };
    std::atomic_bool stop{false}; int launches = 0; bool pending = true;
    while (pending && ++launches < 10) {
        applyRetirements(o.state);
        const auto playable = installedMaps(o); check(playable == count, "every song has exactly one revision after starting");
        auto task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
        check(!task->pending(), "a run with updates left over ends");
        pending = postponedItems(task->snapshot(), "restart") > 0;
        // The playlist only changes once none of its songs would disappear from it.
        const auto shown = Json::parse(readText(list));
        for (const auto& song : shown.at("songs")) {
            bool found = false; for (const auto& item : fs::directory_iterator(o.roots[0])) found = found || mapHash(item.path()) == song["hash"].get<std::string>();
            check(found, "playlist songs stay playable in every launch");
        }
    }
    applyRetirements(o.state);
    std::cout << count << " updates in " << launches << " launches, peak " << most - start << " bytes over the library, limit " << o.retireBytes << "\n";
    check(launches >= 4 && launches <= 7, "a few updates per launch");
    check(most <= start + o.retireBytes + size * 3 / 2, "coexistence is limited");
    check(installedMaps(o) == count, "one revision each"); for (const auto& hash : updated) check(mapHash(o.roots[0] / ("QLS-" + hash)) == hash, "all updated");
    check(server.zipRequests() <= count + launches * 4, "postponed updates are not downloaded for nothing");
}
// What 0.5.1 and older leave when the game closes: it is finished or cleaned, by name.
void oldState(const fs::path& base) {
    auto o = options(base); Server server(base / "server"); const auto work = base / ".quest-library-sync-songs";
    const auto hash = server.add("pending", 5000), loose = server.add("loose", 5000), next = server.add("next", 5000, loose);
    fs::copy(server.base / "loose", o.roots[0] / "loose", fs::copy_options::recursive);
    const auto stage = work / "stage-1766450000000000-7", dest = o.roots[0] / ("QLS-" + hash);
    fs::create_directories(stage); fs::copy(server.base / "pending", stage, fs::copy_options::recursive);
    storage::writeJson(o.state / "active.json", {{"schema", 1}, {"id", "1766450000000000-8"}, {"playlists", Json::array()}, {"retires", Json::array()},
        {"installs", Json::array({{{"stage", stage.string()}, {"path", dest.string()}, {"hash", hash}, {"fingerprint", treeHash(stage)}}})}});
    fs::create_directory(dest); fs::rename(stage / "song.ogg", dest / "song.ogg"); // half moved
    fs::create_directories(work / "stage-1766450000000000-3/sub"); text(work / "stage-1766450000000000-3/sub/song.ogg", "x");
    storage::writeJson(o.state / "task.json", {{"schema", 3}, {"id", "1766450000000000-1"}, {"mode", "both"}, {"status", "preparing"}, {"inventoried", true},
        {"roots", Json::array({o.roots[0].string()})}, {"playlist_roots", Json::array({o.playlistRoots[0].string()})}, {"last_errors", Json::array()}, {"installed", 118},
        {"items", {{"M:" + loose, {{"prepared", false}, {"applied", false}}}, {"M:" + std::string(40, 'd'), {{"prepared", true}, {"applied", true}}}}}});
    text(o.state / "task-cache/1766450000000000-1/abc.data", std::string(50000, 'z')); text(o.state / "task-history/1-1-previous.json", "{}");
    text(o.state / "history/1766450000000000-2.json", "{}");
    const auto made = [](int days) { return std::to_string((std::chrono::system_clock::now() - std::chrono::hours(24 * days)).time_since_epoch().count()); };
    const auto expired = "playlist-backups/" + made(31) + "-2", recent = "playlist-backups/" + made(29) + "-9";
    text(o.state / expired / "0.json", "{}"); text(o.state / recent / "0.json", "{}");
    for (const auto& folder : {o.state, o.playlistRoots[0]}) text(folder / ".qmc-write-1-5-1.tmp", "cut");
    // The archive of 0.4: a copy of an installed map, a replaced one and the only copy of another.
    fs::create_directories(work / "archive/10-1");
    fs::copy(server.base / "loose", work / "archive/10-1/a-loose", fs::copy_options::recursive);
    map(work / "archive/10-2/b-gone", "nowhere else");
    check(leftovers(o) && pendingTask(o), "old work recognised");
    std::atomic_bool stop{false}; Task task(o); task.pass(stop, server.download(), [](auto) {});
    check(!task.pending() && mapHash(dest) == hash && treeHash(dest) == treeHash(server.base / "pending"), "interrupted install of 0.5.1 finished");
    check(server.requests.count("https://cdn.beatsaver.com/" + hash + ".zip") == 0, "without downloading it again");
    check(completeMap(o.roots[0] / ("QLS-" + next)) && completeMap(o.roots[0] / "loose"), "old task continued");
    for (const auto* name : {"active.json", "task-cache", "task-history", ".qmc-write-1-5-1.tmp", expired.c_str()})
        check(!fs::exists(o.state / name), "leftover removed");
    check(!fs::exists(o.playlistRoots[0] / ".qmc-write-1-5-1.tmp") && !fs::exists(work / "stage-1766450000000000-3"), "temporaries removed");
    check(fs::exists(o.state / recent), "recent playlist backups kept");
    check(!fs::exists(work / "archive/10-1") && completeMap(work / "archive/10-2/b-gone") && fs::exists(o.state / "history"), "archived map kept only when nothing replaces it");
    fs::remove_all(work / "archive"); auto again = Task::create(o, "maps"); again->pass(stop, server.download(), [](auto) {});
    check(!fs::exists(work) && !fs::exists(o.state / "history") && !leftovers(o), "history goes with the archive");
}
void damagedState(const fs::path& base) {
    int turn = 0;
    for (const std::string& bad : {std::string("{\"schema\":1,\"insta"), std::string(), std::string("[]"), std::string("{\"schema\":9,\"installs\":[],\"playlists\":[]}"),
                                   std::string(200000, '['), std::string(300, '\0')}) {
        const auto place = base / std::to_string(turn++); auto o = options(place); Server server(place / "server");
        const auto hash = server.add("song", 3000), older = server.add("older", 3000);
        fs::copy(server.base / "older", o.roots[0] / "older", fs::copy_options::recursive);
        const std::string url = "https://example.com/a.bplist"; storage::writeJson(o.playlistRoots[0] / "a.bplist", server.songs(url, {})); server.songs(url, {hash});
        text(o.playlistRoots[0] / "broken.bplist", bad);
        for (const auto* name : {"active.json", "task.json", "retire.json", "map-hashes.json", "crash-guard.json"}) text(o.state / name, bad);
        text(o.roots[0] / ("QLS-" + std::string(40, 'c')) / "song.ogg", "never finished");
        applyRetirements(o.state);
        check(!pendingTask(o), "unreadable task is not a task");
        std::atomic_bool stop{false}; auto task = Task::create(o, "both");
        for (int pass = 0; task->pending() && pass < 9; ++pass) task->pass(stop, server.download(), [](auto) {});
        check(!task->pending() && mapHash(o.roots[0] / ("QLS-" + hash)) == hash && completeMap(o.roots[0] / "older"), "unreadable state never blocks nor loses maps");
        check(!fs::exists(o.state / "active.json") && !fs::exists(o.roots[0] / ("QLS-" + std::string(40, 'c'))), "half installs without a journal are removed");
        check(readText(o.playlistRoots[0] / "broken.bplist") == bad, "unreadable playlist left as it is");
    }
}
void crashLoops(const fs::path& base) {
    auto o = options(base); Server server(base / "server");
    const auto good = server.add("good", 3000), bad = server.add("bad", 3000);
    const std::string url = "https://example.com/a.bplist"; auto list = o.playlistRoots[0] / "a.bplist";
    storage::writeJson(list, server.songs(url, {})); server.songs(url, {bad, good});
    const CrashGuard guard(o.state); for (int i = 0; i < 3; ++i) guard.enter("install " + bad);
    std::atomic_bool stop{false}; auto task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
    check(!task->pending() && !fs::exists(o.roots[0] / ("QLS-" + bad)) && completeMap(o.roots[0] / ("QLS-" + good)), "a map that closed the game three times is left out");
    check(Json::parse(readText(list))["songs"].size() == 2, "its playlist still updates");
    CrashGuard(o.state).forget(); check(!fs::exists(o.state / "crash-guard.json"), "asking by hand tries again");
    task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {});
    check(completeMap(o.roots[0] / ("QLS-" + bad)) && !fs::exists(o.state / "crash-guard.json"), "and leaves no note when it works");
    // Interrupted scans note each map, but only those that were not known.
    map(o.roots[0] / "fresh", "fresh"); guard.enter("scan"); guard.enter("scan");
    for (int i = 0; i < 3; ++i) guard.enter("read " + (o.roots[0] / "fresh").string());
    auto report = run(o, false, stop, server.download(), [](auto) {});
    check(report["errors"].size() == 1 && report["checked_maps"] == 2, "a map that cannot be read without closing the game is skipped");
    for (int i = 0; i < 3; ++i) guard.enter("recover");
    text(o.state / "active.json", "{}"); recover(o); check(!fs::exists(o.state / "active.json") && guard.attempts("recover") == 0, "recovery gives up too");
}
void networkTrouble(const fs::path& base) {
    auto o = options(base); Server server(base / "server"); o.ahead = 0;
    std::vector<std::string> hashes; for (int i = 0; i < 20; ++i) { hashes.push_back(server.add("m" + std::to_string(i), 1000)); }
    for (int i = 0; i < 4; ++i) { // hosts that no longer exist come first
        auto dead = playlist(hashes[0]); dead["customData"]["syncURL"] = "https://dead" + std::to_string(i) + ".example/x.bplist"; storage::writeJson(o.playlistRoots[0] / ("a" + std::to_string(i) + ".bplist"), dead);
    }
    const std::string url = "https://example.com/z.bplist"; storage::writeJson(o.playlistRoots[0] / "z.bplist", server.songs(url, {})); server.songs(url, hashes);
    bool wifi = false; int asked = 0; const auto real = server.download();
    Download network = [&](const std::string& address, Payload& body, uint64_t limit, std::atomic_bool& cancel) {
        ++asked;
        if (!wifi) throw std::runtime_error("no route"); if (address == "https://api.beatsaver.com/") throw HttpError(404, "root");
        real(address, body, limit, cancel);
    };
    std::atomic_bool stop{false}; auto task = Task::create(o, "both");
    for (int i = 0; i < 20; ++i) rejects([&] { task->pass(stop, network, [](auto) {}); }, "without a connection the pass stops");
    check(task->pending() && task->doneCount() == 0 && asked <= 80, "an evening without Wi-Fi gives nothing up and asks little");
    wifi = true; task->pass(stop, network, [](auto) {});
    check(installedMaps(o) == 20, "dead hosts do not stop the others");
    for (int i = 0; i < 8 && task->pending(); ++i) task->pass(stop, network, [](auto) {});
    check(!task->pending() && describeProgress(task->snapshot()).find("Skipped: 4") != std::string::npos, "dead hosts are given up");
    // Busy server and a transfer cut short.
    const auto late = server.add("late", 1000); server.songs(url, {late}); int busy = 2; bool cut = true;
    Download slow = [&](const std::string& address, Payload& body, uint64_t limit, std::atomic_bool& cancel) {
        if (address.ends_with(".zip") && busy-- > 0) throw HttpError(429, "busy");
        if (address.ends_with(".zip") && std::exchange(cut, false)) { body.expect(500); body.write("half", 4); throw std::runtime_error("Incomplete download"); }
        network(address, body, limit, cancel);
    };
    for (int i = 0; i < 4; ++i) fs::remove(o.playlistRoots[0] / ("a" + std::to_string(i) + ".bplist"));
    task = Task::create(o, "playlists"); task->pass(stop, slow, [](auto) {}); check(task->pending(), "a cut transfer is retried later");
    task->pass(stop, slow, [](auto) {}); check(!task->pending() && completeMap(o.roots[0] / ("QLS-" + late)), "busy answers and cut transfers recover");
}
void downloads(const fs::path& base) {
    // Larger than the memory limit: through one file, removed afterwards.
    auto o = options(base / "spill"); Server server(base / "server"); const auto big = server.add("big", 300000);
    const std::string url = "https://example.com/a.bplist"; storage::writeJson(o.playlistRoots[0] / "a.bplist", server.songs(url, {})); server.songs(url, {big});
    o.memoryBytes = 100000; uint64_t most = 0; o.boundary = [&](const auto& point) { if (point == "staged") most = treeBytes(o.state); };
    std::atomic_bool stop{false}; auto report = run(o, true, stop, server.download(), [](auto) {});
    check(report["installed_maps"] == 1 && most > 300000, "a ZIP too large for memory goes through a file");
    for (const auto& item : fs::directory_iterator(o.state)) check(!item.path().filename().string().starts_with("download-"), "and the file is gone");
    // Downloading ahead is faster, stays within its memory and installs the same.
    std::vector<std::string> hashes; for (int i = 0; i < 24; ++i) hashes.push_back(server.add("m" + std::to_string(i), 20000));
    server.songs(url, hashes); server.delay = std::chrono::milliseconds(60); long long took[2];
    for (const size_t ahead : {0, 4}) {
        auto each = options(base / ("ahead" + std::to_string(ahead))); each.ahead = ahead; storage::writeJson(each.playlistRoots[0] / "a.bplist", server.songs(url, {})); server.songs(url, hashes);
        server.requests.clear(); const auto start = std::chrono::steady_clock::now();
        report = run(each, true, stop, server.download(), [](auto) {});
        took[ahead ? 1 : 0] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        check(report["installed_maps"] == 24 && installedMaps(each) == 24 && server.zipRequests() == 24, "each ZIP requested once");
    }
    std::cout << "24 maps, 60 ms each: " << took[0] << " ms one by one, " << took[1] << " ms ahead\n";
    check(took[1] < took[0], "downloading ahead helps");
    // Stopping with transfers in progress does not wait for the rest, and nothing done is lost.
    auto cut = options(base / "cancel"); storage::writeJson(cut.playlistRoots[0] / "a.bplist", server.songs(url, {})); server.songs(url, hashes);
    int installs = 0; cut.installed = [&](const auto&, long long, long long) { if (++installs == 5) stop = true; };
    auto task = Task::create(cut, "both"); try { task->pass(stop, server.download(), [](auto) {}); } catch (const std::exception&) {}
    check(task->pending(), "stopping leaves the task unfinished"); task->cancel();
    check(!pendingTask(cut) && installedMaps(cut) == 5 && !fs::exists(cut.state / "active.json"), "cancelling leaves whole maps");
    stop = false; server.requests.clear(); task = Task::create(cut, "both"); task->pass(stop, server.download(), [](auto) {});
    check(!task->pending() && installedMaps(cut) == 24 && server.zipRequests() == 19, "starting again only fetches what was missing");
}
// A synced playlist asks for a revision that is not the latest one.
void olderRequest(const fs::path& base) {
    auto o = options(base); Server server(base / "server"); std::atomic_bool stop{false};
    const auto a = server.add("a", 1000), b = server.add("b", 1000), c = server.add("c", 1000);
    for (const auto& hash : {a, b, c}) server.details[hash] = {{"versions", Json::array({version(a, "Uploaded", "2024-01-01"), version(b, "Uploaded", "2025-01-01"), version(c, "Published", "2026-01-01")})}};
    fs::copy(server.base / "a", o.roots[0] / "a", fs::copy_options::recursive);
    const std::string url = "https://example.com/a.bplist"; storage::writeJson(o.playlistRoots[0] / "a.bplist", server.songs(url, {a})); server.songs(url, {b});
    auto own = playlist(a); own.erase("customData"); storage::writeJson(o.playlistRoots[0] / "own.bplist", own);
    for (int i = 0; i < 2; ++i) { auto task = Task::create(o, "both"); task->pass(stop, server.download(), [](auto) {}); check(!task->pending(), "done"); applyRetirements(o.state); }
    check(installedMaps(o) == 1 && completeMap(o.roots[0] / ("QLS-" + b)) && server.zipRequests() == 1, "one revision: the one the playlist asks for");
    check(Json::parse(readText(o.playlistRoots[0] / "own.bplist"))["songs"][0]["hash"] == b, "local playlist follows it");
}
void interruptedDeletes(const fs::path& base) {
    auto o = options(base); Server server(base / "server"); std::atomic_bool stop{false};
    std::vector<fs::path> old;
    for (const auto* name : {"cut", "edited", "orphan"}) {
        const auto hash = server.add(name, 1000); old.push_back(o.roots[0] / name); fs::copy(server.base / name, old.back(), fs::copy_options::recursive);
        server.add(std::string(name) + "-new", 1000, hash);
    }
    auto report = run(o, false, stop, server.download(), [](auto) {}); check(report["updated_maps"] == 3, "three updates");
    fs::remove(old[0] / "Info.dat"); fs::remove(old[0] / "song.ogg"); // stopped while deleting it
    text(old[1] / "song.ogg", "edited by hand");
    const auto queue = Json::parse(readText(o.state / "retire.json")).at("items");
    for (const auto& item : queue) if (item["path"] == old[2].string()) fs::remove(fs::path(item["replacement"].get<std::string>()) / "Expert.dat");
    text(old[0] / "Hard.dat.qmc-tmp", "left by the compressor");
    check(applyRetirements(o.state) == 1 && !fs::exists(old[0]), "an interrupted delete is finished");
    check(completeMap(old[1]) && completeMap(old[2]), "edited maps, and those whose replacement is damaged, stay");
}

}
int main(int argc, char** argv) {
    auto root = fs::temp_directory_path() / ("qls-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        if (argc == 3) {
            auto actual = mapHash(fs::path(argv[1]));
            check(actual == lower(argv[2]), "real map hash mismatch");
            std::cout << actual << " verified\n"; return 0;
        }
        basic(); recovery(root / "recovery"); conflicts(root / "conflicts"); integration(root / "integration"); edgeCases(root / "edges"); runtimeRegressions(root / "runtime"); verificationAndDaemon(root / "daemon"); durableTasks(root / "tasks"); taskRetries(root / "retry"); unavailableSongs(root / "gone"); boundedAttempts(root / "bounded"); archives(root / "zip"); generatedPreviews(root / "previews"); compressedMaps(root / "packed"); backgroundUpdates(root / "background"); publishing(root / "publish"); littleSpace(root / "space"); replacedRevisions(root / "replaced"); oldState(root / "old"); damagedState(root / "damaged"); crashLoops(root / "loops"); networkTrouble(root / "network"); downloads(root / "downloads"); interruptedDeletes(root / "deletes"); olderRequest(root / "older");
        std::cout << checks << " checks passed\n"; fs::remove_all(root); return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << "\nFixtures retained: " << root << "\n"; return 1; }
}
