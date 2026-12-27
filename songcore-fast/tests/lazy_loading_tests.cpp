#include "Utils/CatalogCache.hpp"
#include "Utils/CacheSerialization.hpp"
#include "Utils/InfoDocument.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace SongCore::Utils;
void check(bool result, const char* message) { if (!result) throw std::runtime_error(message); }
void write(const fs::path& path, std::string_view text) { std::ofstream file(path, std::ios::binary); file << text; }
void prepare(CatalogCacheSession& session) {
    InfoDocument info(session.path);
    session.info = CatalogInfoFingerprint(info.path.filename().generic_string(), info.bytes);
    session.identity = {info.path, session.path / "Expert.dat"};
    session.duration = session.identity; session.duration.push_back(session.path / "song.egg");
    session.selective = true;
}
int main() {
    auto root = fs::temp_directory_path() / ("songcore-lazy-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); } } cleanup{root};
    try {
        fs::create_directories(root);
        write(root / "Info.dat", R"({"_version":"2.1.0"})");
        write(root / "Expert.dat", "notes"); write(root / "song.egg", "audio");
        const std::string hash(40, 'A');
        SelectiveCacheRecord record;
        CatalogCacheSession cold(root, true); prepare(cold);
        check(!cold.snapshot && cold.Reconcile(record) && cold.snapshot, "cold load must validate before assigning an identity");
        check(!record.sha1 && !record.songDuration, "cold duration must stay deferred");
        record.sha1 = hash; // production calculates the unchanged canonical SHA1 here
        record.songDuration = 180.0f;
        rapidjson::Document doc;
        auto json = SerializeCacheRecord(record, doc.GetAllocator());
        SelectiveCacheRecord restored;
        check(DeserializeCacheRecord(json, restored) && restored == record, "catalogue hints did not persist");
        CatalogCacheSession warm(root, true); prepare(warm);
        check(warm.Reconcile(restored) && !warm.snapshot && restored.sha1 == hash && restored.songDuration == 180,
            "warm catalogue performed dependency metadata queries");
        auto originalTime = fs::last_write_time(root / "Expert.dat");
        write(root / "Expert.dat", "edits"); fs::last_write_time(root / "Expert.dat", originalTime);
        CatalogCacheSession bootEdited(root, true); prepare(bootEdited);
        check(bootEdited.Reconcile(restored) && !bootEdited.snapshot, "in-place note edit caused boot verification");
        CatalogCacheSession selected(root, false, true); prepare(selected);
        check(selected.Reconcile(restored) && selected.snapshot, "selected dependencies not checked");
        auto read = restored; selected.PrepareRead(read);
        check(!read.sha1,
            "selection trusted a SHA1 after an edit preserving size and time");
        check(restored.sha1 == hash, "verification dirtied the persisted catalogue before hashing");
        restored.sha1 = hash;
        check(selected.Reconcile(restored), "second lookup failed");
        read = restored; selected.PrepareRead(read);
        check(read.sha1 == hash, "same request invalidated its computed SHA1 twice");
        CatalogCacheSession selectedAgain(root, false, true); prepare(selectedAgain);
        check(selectedAgain.Reconcile(restored), "subsequent selection lookup failed");
        read = restored; selectedAgain.PrepareRead(read);
        check(!read.sha1, "subsequent request skipped content verification");
        restored.sha1 = hash;
        fs::remove(root / "Expert.dat"); fs::remove(root / "song.egg");
        CatalogCacheSession missingBoot(root, true); prepare(missingBoot);
        check(missingBoot.Reconcile(restored) && !missingBoot.snapshot, "missing files were eagerly checked at boot");
        CatalogCacheSession missingSelection(root, false, true); prepare(missingSelection);
        check(missingSelection.Reconcile(restored) && !restored.sha1 && !restored.durationFingerprint,
            "selected missing files authorized cached playback");
        write(root / "Info.dat", R"({"_version":"2.1.0","_songName":"changed"})");
        restored.sha1 = hash;
        CatalogCacheSession infoEdited(root, true); prepare(infoEdited);
        check(infoEdited.Reconcile(restored) && infoEdited.snapshot && !restored.sha1, "Info changes reused catalogue identity");
        CatalogCacheSession badHash(root, true); prepare(badHash);
        restored.sha1 = "invalid cache";
        check(badHash.Reconcile(restored) && badHash.snapshot, "malformed cached hash used as a level ID");
        check(!restored.sha1, "malformed hash survived unchanged file fingerprints");
        check(MatchesLevelIdentity("custom_level_" + hash, std::string(40, 'a')), "normal hash mismatch");
        check(MatchesLevelIdentity("custom_level_" + hash + " WIP", hash), "WIP hash mismatch");
        check(!MatchesLevelIdentity("custom_level_" + hash, std::string(40, 'B')), "changed hash authorized stale identity");
        check(!MatchesLevelIdentity("custom_level_" + hash + "suffix", hash), "unexpected ID suffix accepted");
        std::cout << "Lazy catalogue: no dependency snapshot on warm boot; selection forces canonical reread, missing-file rejection and identity checks passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
