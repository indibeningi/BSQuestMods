#include "Utils/FileSnapshot.hpp"
#include "Utils/CatalogCache.hpp"
#include <rapidjson/document.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("Provide local map fixtures directory");
        size_t maps = 0, captures = 0, lookups = 0, extra = 0, warmCaptures = 0;
        for (const auto& entry : fs::directory_iterator(argv[1])) {
            if (!entry.is_directory()) continue;
            auto root = entry.path();
            auto info = root / "Info.dat"; if (!fs::exists(info)) info = root / "info.dat";
            if (!fs::exists(info)) continue;
            std::ifstream input(info, std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(input)), {});
            rapidjson::Document doc; doc.Parse(text.c_str());
            if (doc.HasParseError() || !doc.IsObject()) throw std::runtime_error("Invalid corpus Info.dat");
            std::vector<fs::path> required, repeated, identity{info};
            if (doc.HasMember("_difficultyBeatmapSets")) {
                required.push_back(root / doc["_songFilename"].GetString());
                required.push_back(root / doc["_coverImageFilename"].GetString());
                for (const auto& set : doc["_difficultyBeatmapSets"].GetArray()) for (const auto& diff : set["_difficultyBeatmaps"].GetArray()) {
                    auto file = root / diff["_beatmapFilename"].GetString(); required.push_back(file); repeated.push_back(file); identity.push_back(file);
                }
            } else {
                required.push_back(root / doc["audio"]["songFilename"].GetString());
                required.push_back(root / doc["coverImageFilename"].GetString());
                required.push_back(root / doc["audio"]["audioDataFilename"].GetString());
                identity.push_back(required.back());
                for (const auto& diff : doc["difficultyBeatmaps"].GetArray()) for (auto key : {"beatmapDataFilename", "lightshowDataFilename"}) {
                    auto file = root / diff[key].GetString(); required.push_back(file); repeated.push_back(file); identity.push_back(file);
                }
            }
            SongCore::Utils::CatalogCacheSession cold(root, true);
            cold.info = SongCore::Utils::CatalogInfoFingerprint(info.filename().generic_string(), text);
            cold.identity = identity; cold.duration = identity; cold.duration.push_back(required.front()); cold.selective = true;
            SongCore::Utils::SelectiveCacheRecord record;
            if (!cold.Reconcile(record) || !record.identityFingerprint || !record.durationFingerprint)
                throw std::runtime_error("Cold corpus dependencies could not be validated");
            record.sha1 = std::string(40, 'A');
            SongCore::Utils::CatalogCacheSession warm(root, true);
            warm.info = cold.info; warm.identity = cold.identity; warm.duration = cold.duration; warm.selective = true;
            if (!warm.Reconcile(record)) throw std::runtime_error("Warm catalogue failed");
            warmCaptures += warm.snapshot ? warm.snapshot->queries : 0;
            SongCore::Utils::FileSnapshot snapshot(root);
            const auto initial = snapshot.queries;
            for (const auto& path : required) if (snapshot.Exists(path) != fs::exists(path)) throw std::runtime_error("Verification differs from filesystem");
            for (const auto& path : repeated) if (!snapshot.Exists(path)) throw std::runtime_error("Repeated validation lost a file");
            captures += initial; lookups += required.size() + repeated.size(); extra += snapshot.queries - initial; ++maps;
        }
        if (!maps || extra || warmCaptures) throw std::runtime_error("Shared checks performed extra metadata queries on corpus");
        std::cout << "maps=" << maps << " captured_metadata=" << captures << " shared_checks=" << lookups << " extra_metadata_queries=" << extra << " warm_dependency_captures=" << warmCaptures << '\n';
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
