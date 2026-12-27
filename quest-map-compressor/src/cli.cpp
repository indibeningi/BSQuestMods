#include "compressor.hpp"
#include <csignal>
#include <fstream>
#include <iostream>
namespace { std::atomic_bool cancelled{false}; void stop(int) { cancelled = true; } }
int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "Usage: map-compressor <maps-directory> [--apply] [--codec opus|vorbis] [--bitrate 128] [--minify-json-changes-hashes] [--report file.json]\n";
            return 2;
        }
        qmc::Options options; std::filesystem::path reportPath;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--apply") options.apply = true;
            else if (arg == "--bitrate" && i + 1 < argc) options.bitrateKbps = std::stoi(argv[++i]);
            else if (arg == "--codec" && i + 1 < argc) options.codec = argv[++i];
            else if (arg == "--report" && i + 1 < argc) reportPath = argv[++i];
            else if (arg == "--minify-json-changes-hashes") options.minifyJson = true;
            else throw std::runtime_error("Unknown or incomplete argument: " + arg);
        }
        std::signal(SIGINT, stop);
        auto report = qmc::run(argv[1], options, cancelled, [](const auto& name) { std::cerr << name << '\n'; });
        std::cout << report.dump(2) << '\n';
        if (!reportPath.empty()) {
            std::ofstream file(reportPath); file << report.dump(2) << '\n'; file.close();
            if (!file) throw std::runtime_error("Cannot save report");
        }
        bool failed = false;
        for (const auto& row : report["files"]) if (row["status"] == "error") { std::cerr << row["error"].get<std::string>() << '\n'; failed = true; }
        if (failed) return 1;
        return cancelled ? 130 : 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
