#include "compressor.hpp"
#include "map_files.hpp"
#include <iostream>
#include <stdexcept>
#include <fstream>
#include <chrono>
int main() {
    try {
        const std::string input = " { \"a\" : [ 1.000, 1e-09, -0 ], \"s\": \"a \\\" b\\\\ c\" } \n";
        auto result = qmc::minify(input);
        if (result != "{\"a\":[1.000,1e-09,-0],\"s\":\"a \\\" b\\\\ c\"}") throw std::runtime_error("Token-preserving minify failed");
        if (qmc::minify(result) != result) throw std::runtime_error("Not idempotent");
        bool rejected = false;
        try { qmc::minify("{invalid}"); } catch (...) { rejected = true; }
        if (!rejected) throw std::runtime_error("Invalid JSON accepted");
        const auto folder = qmc::fs::temp_directory_path() / ("qmc-audio-path-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        qmc::fs::create_directories(folder);
        struct Cleanup { qmc::fs::path path; ~Cleanup() { std::error_code ec; qmc::fs::remove_all(path, ec); } } cleanup{folder};
        std::atomic_bool cancel{false};
        { std::ofstream file(folder / "digest.bin", std::ios::binary); file << "abc"; }
        if (qmc::audioFingerprint(folder / "digest.bin", cancel) != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
            throw std::runtime_error("SHA-256 source binding differs from standard vector");
        { std::ofstream file(folder / "digest.bin", std::ios::binary | std::ios::trunc); }
        if (qmc::audioFingerprint(folder / "digest.bin", cancel) != "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
            throw std::runtime_error("SHA-256 empty binding differs from standard vector");
        { std::ofstream file(folder / "song.egg"); file << "fixture"; }
        // Unfinished files of every version go; the player's own files never do.
        const char* ours[] = {"song.egg.qmc-tmp", "song.egg.qmc-0123.qmc-tmp", "song.egg.qmc-txn.json", ".qmc-restore.json",
                              ".qmc-restore-ab-original.zip", "song.egg.qmc-new.tmp", ".qmc-write-1-2-3.tmp"};
        const char* others[] = {"song.egg.tmp", "notes.qmc-tmp.dat", ".qmc-originals.json", ".qmc-results.json", "qmc-preview-1.ogg"};
        for (const auto* name : ours) std::ofstream(folder / name) << "x";
        for (const auto* name : others) std::ofstream(folder / name) << "x";
        if (qmc::removeLeftovers(folder) != std::size(ours)) throw std::runtime_error("Unfinished files not recognised");
        for (const auto* name : others) if (!qmc::fs::remove(folder / name)) throw std::runtime_error("Removed a file that is not unfinished work");
        {
            qmc::Temporary candidate(folder / "song.egg");
            candidate.write("new", 3);
            bool refused = false;
            try { candidate.commit(cancel, [] { throw std::runtime_error("changed"); }); } catch (...) { refused = true; }
            if (!refused || qmc::fs::file_size(folder / "song.egg") != 7) throw std::runtime_error("Replaced a file that had changed");
        }
        if (qmc::fs::exists(folder / "song.egg.qmc-tmp")) throw std::runtime_error("Abandoned temporary left behind");
        qmc::replaceFile(folder / "song.egg", "new", 3, cancel);
        if (qmc::fs::file_size(folder / "song.egg") != 3) throw std::runtime_error("File not replaced");
        { std::ofstream file(folder / "Info.dat"); file << R"({"_songFilename":"song.egg"})"; }
        if (qmc::songAudioPath(folder) != qmc::fs::canonical(folder / "song.egg")) throw std::runtime_error("V2 audio lookup failed");
        qmc::fs::remove(folder / "Info.dat");
        { std::ofstream file(folder / "info.dat"); file << R"({"audio":{"songFilename":"song.egg","previewFilename":"absent.egg"}})"; }
        if (qmc::songAudioPath(folder) != qmc::fs::canonical(folder / "song.egg")) throw std::runtime_error("V4 direct lookup should not load previews");
        { std::ofstream file(folder / "info.dat"); file << R"({"_songFilename":"../outside.egg"})"; }
        rejected = false;
        try { qmc::songAudioPath(folder); } catch (...) { rejected = true; }
        if (!rejected) throw std::runtime_error("Audio lookup allowed path traversal");
        std::cout << "Core tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
