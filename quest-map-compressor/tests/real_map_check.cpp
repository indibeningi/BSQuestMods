#include "restore.hpp"
#include "restore_library.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::string bytes(const qmc::fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    check(bool(file), "Cannot open comparison file");
    return {std::istreambuf_iterator<char>(file), {}};
}
}
int main(int argc, char** argv) {
    try {
        check(argc == 2 || argc == 4, "Usage: real-map-check <map> [original.zip expected-hash]");
        const qmc::fs::path original = argv[1];
        const auto hash = qmc::mapHash(original);
        if (argc == 2) { std::cout << hash << '\n'; return 0; }
        check(hash == argv[3], "Hash differs from BeatSaver manifest");
        const auto folder = qmc::fs::temp_directory_path() / ("qmc-roundtrip-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        qmc::fs::create_directory(folder);
        struct Cleanup { qmc::fs::path path; ~Cleanup() { std::error_code ec; qmc::fs::remove_all(path, ec); } } cleanup{folder};
        const auto copy = folder / "map";
        qmc::fs::copy(original, copy, qmc::fs::copy_options::recursive);
        std::atomic_bool cancel{false};
        qmc::Options options; options.apply = true;
        const auto compression = qmc::run(copy, options, cancel);
        check(compression.at("saved_bytes").get<std::int64_t>() > 0, "Fixture did not compress");
        check(qmc::mapHash(copy) == hash, "Compression changed identity");
        const qmc::fs::path zip = argv[2];
        const auto content = bytes(zip);
        const auto restored = qmc::restoreLibraries({copy}, {}, [&](const std::string&, std::size_t, std::atomic_bool&) {
            return std::vector<std::uint8_t>(content.begin(), content.end());
        }, cancel);
        if (restored.at("errors") != 0 || restored.at("restored_audio").get<unsigned>() == 0 || restored.at("safe_to_uninstall") != true)
            throw std::runtime_error("Restoration did not finish cleanly: " + restored.dump());
        for (const auto& entry : qmc::fs::recursive_directory_iterator(original)) {
            if (!entry.is_regular_file()) continue;
            check(bytes(entry.path()) == bytes(copy / entry.path().lexically_relative(original)),
                  "Restoration differs from original bytes");
        }
        check(qmc::mapHash(copy) == hash, "Restoration changed identity");
        check(!qmc::fs::exists(copy / ".qmc-originals.json"), "Restored metadata was not cleared");
        std::cout << nlohmann::json{{"hash", hash}, {"saved_bytes", compression.at("saved_bytes")},
            {"restore", restored}, {"all_original_bytes_match", true}}.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
