#include "Utils/FileSnapshot.hpp"
#include "Utils/SelectiveCache.hpp"
#include <vector>
#include "Utils/CacheSerialization.hpp"
#include <fstream>
#include <iostream>
#include <chrono>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace SongCore::Utils;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void write(const fs::path& path, const char* text) { std::ofstream out(path); out << text; }
int main() {
    auto root = fs::temp_directory_path() / ("songcore-selective-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); } } cleanup{root};
    try {
        fs::create_directories(root / "nested");
        write(root / "Info.dat", "info"); write(root / "Expert.dat", "notes");
        write(root / "song.egg", "audio"); write(root / "cover.jpg", "cover");
        std::vector<fs::path> identity{root / "Info.dat", root / "Expert.dat"};
        auto duration = identity; duration.push_back(root / "song.egg");
        FileSnapshot first(root);
        auto queries = first.queries;
        for (int i = 0; i < 100; ++i) for (const auto& file : identity) check(first.Exists(file), "existing file not found");
        check(first.queries == queries, "validation repeated filesystem metadata queries");
        check(!first.Exists(root / "missing.dat") && !first.Exists(root / "missing.dat") && first.queries == queries + 1, "negative lookup not reused");
        SelectiveCacheRecord cache;
        cache.directoryHash = *first.LegacyHash(); cache.sha1 = std::string(40, 'A'); cache.songDuration = 180;
        ReconcileCache(cache, *first.LegacyHash(), true, first.Fingerprint(identity), first.Fingerprint(duration));
        check(cache.sha1 && cache.songDuration, "unchanged legacy cache lost on migration");
        rapidjson::Document doc;
        auto encoded = SerializeCacheRecord(cache, doc.GetAllocator());
        SelectiveCacheRecord decoded;
        check(DeserializeCacheRecord(encoded, decoded) && decoded == cache, "selective cache persistence lost fields");
        fs::last_write_time(root / "cover.jpg", fs::last_write_time(root / "cover.jpg") + std::chrono::seconds(3));
        FileSnapshot cover(root);
        ReconcileCache(cache, *cover.LegacyHash(), true, cover.Fingerprint(identity), cover.Fingerprint(duration));
        check(cache.sha1 && cache.songDuration, "cover invalidated song identity or duration");
        write(root / "song.egg", "different length audio");
        FileSnapshot audio(root);
        ReconcileCache(cache, *audio.LegacyHash(), true, audio.Fingerprint(identity), audio.Fingerprint(duration));
        check(cache.sha1 && !cache.songDuration, "audio must invalidate duration only");
        cache.songDuration = 200;
        write(root / "Expert.dat", "changed notes");
        FileSnapshot notes(root);
        ReconcileCache(cache, *notes.LegacyHash(), true, notes.Fingerprint(identity), notes.Fingerprint(duration));
        check(!cache.sha1 && !cache.songDuration, "map edits must invalidate identity and duration fallback");
        write(root / "nested" / "Light.dat", "lighting");
        auto v4 = identity; v4.push_back(root / "nested" / "Light.dat");
        auto before = notes.Fingerprint(v4);
        check(before.has_value(), "nested dependency not fingerprinted");
        check(notes.LegacyCovers(identity) && !notes.LegacyCovers(v4), "legacy validation coverage incorrect");
        SelectiveCacheRecord oldNested;
        oldNested.directoryHash = *notes.LegacyHash(); oldNested.sha1 = "unvalidated nested file"; oldNested.songDuration = 100;
        ReconcileCache(oldNested, *notes.LegacyHash(), true, before, before, false, false);
        check(!oldNested.sha1 && !oldNested.songDuration, "legacy cache authorized unvalidated nested content");
        write(root / "nested" / "Light.dat", "changed nested lighting");
        FileSnapshot nested(root);
        check(nested.Fingerprint(v4) != before, "nested file changes were missed");
        write(root / "AudioData.dat", "v4 analysis");
        v4.push_back(root / "AudioData.dat");
        auto v4Duration = v4; v4Duration.push_back(root / "song.egg");
        FileSnapshot analysis(root);
        SelectiveCacheRecord v4Cache;
        ReconcileCache(v4Cache, *analysis.LegacyHash(), true, analysis.Fingerprint(v4), analysis.Fingerprint(v4Duration));
        v4Cache.sha1 = "v4 canonical"; v4Cache.songDuration = 100;
        write(root / "AudioData.dat", "changed v4 analysis data");
        FileSnapshot editedAnalysis(root);
        ReconcileCache(v4Cache, *editedAnalysis.LegacyHash(), true, editedAnalysis.Fingerprint(v4), editedAnalysis.Fingerprint(v4Duration));
        check(!v4Cache.sha1 && !v4Cache.songDuration, "V4 audio analysis was omitted from canonical dependencies");
        fs::remove(root / "Expert.dat");
        FileSnapshot missing(root);
        cache.sha1 = "must expire";
        ReconcileCache(cache, *missing.LegacyHash(), true, missing.Fingerprint(identity), missing.Fingerprint(duration));
        check(!cache.sha1 && !cache.songDuration, "missing dependencies authorized cached values");
        rapidjson::Document legacy; legacy.Parse(R"({"directoryHash":7,"sha1":"legacy","songDuration":180})");
        check(DeserializeCacheRecord(legacy, decoded) && decoded.songDuration == 180 && !decoded.identityFingerprint, "old cache format rejected");
        check(!decoded.sha1, "malformed persistent hash was trusted");
        rapidjson::Document bad; bad.Parse(R"({"directoryHash":"invalid"})");
        check(!DeserializeCacheRecord(bad, decoded), "malformed mandatory field accepted");
        bad.Parse(R"({"directoryHash":3,"songDuration":-1})");
        check(DeserializeCacheRecord(bad, decoded) && !decoded.songDuration, "negative duration accepted");
        std::cout << "Shared checks, selective invalidation and serialization passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
