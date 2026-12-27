#include "sync.hpp"
#include "storage.hpp"
#include <cstdlib>
#include <fstream>
#include <iostream>
using namespace qls;
int main(int argc, char** argv) {
    try {
        if (argc < 3) return 2;
        fs::path base = fs::absolute(argv[2]); Options o;
        o.state = base / "state"; o.roots = {base / "songs"}; o.playlistRoots = {base / "playlists"};
        if (std::string(argv[1]) == "abandon") { // closed too many times: dropped, everything playable
            recover(o); sweep(o);
            return fs::exists(o.state / "active.json") || leftovers(o) || !completeMap(o.roots[0] / "original") ? 7 : 0;
        }
        if (std::string(argv[1]) == "recover") {
            // With a third argument the recovery itself is killed there.
            if (argc == 4) o.boundary = [point = std::string(argv[3])](const auto& reached) { if (point == reached) std::_Exit(73); };
            recover(o); recover(o);
            for (const auto* name : {"one", "two"}) {
                if (Json::parse(readText(o.playlistRoots[0] / (std::string(name) + ".bplist"))).at("playlistTitle") != "new") return 3;
            }
            if (!completeMap(o.roots[0] / "original")) return 4;
            if (!completeMap(o.roots[0] / "new") || leftovers(o) || fs::exists(o.state / "active.json")) return 5;
            return 0;
        }
        if (argc != 4) return 2;
        fs::create_directories(o.state); fs::create_directories(o.playlistRoots[0]);
        auto old = o.roots[0] / "original", stage = base / ".quest-library-sync-songs/stage-1-1";
        for (const auto& dir : {old, stage}) {
            fs::create_directories(dir);
            storage::writeJson(dir / "Info.dat", {{"_songFilename", "song.ogg"}, {"_difficultyBeatmapSets", Json::array({{{"_difficultyBeatmaps", Json::array({{{"_beatmapFilename", "Expert.dat"}}})}}})}});
            std::ofstream(dir / "song.ogg") << "audio"; std::ofstream(dir / "Expert.dat") << dir.filename().string();
        }
        Json before{{"playlistTitle", "old"}, {"songs", Json::array({{{"hash", mapHash(old)}}})}};
        Json after{{"playlistTitle", "new"}, {"songs", Json::array({{{"hash", mapHash(stage)}}})}};
        Json tx{{"schema", 1}, {"id", "1-1"},
            {"installs", Json::array({{{"stage", stage.string()}, {"path", (o.roots[0] / "new").string()}, {"hash", mapHash(stage)}, {"fingerprint", treeHash(stage)}}})},
            {"playlists", Json::array()}};
        for (const auto* name : {"one", "two"}) {
            auto path = o.playlistRoots[0] / (std::string(name) + ".bplist");
            storage::writeJson(path, before); tx["playlists"].push_back(playlistEdit(path, before, after));
        }
        std::string point = argv[3];
        o.boundary = [point](const auto& reached) { if (point == reached) std::_Exit(73); };
        commit(o, tx); return 6;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
