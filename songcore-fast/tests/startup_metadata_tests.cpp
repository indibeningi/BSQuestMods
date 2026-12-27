#include "Utils/InfoDocument.hpp"
#include "Utils/DirectoryFingerprint.hpp"
#include <iostream>
#include <chrono>
namespace fs = std::filesystem;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::optional<int> reference(const fs::path& path) {
    int hash = 0; bool hasFile = false;
    for (const auto& entry : fs::directory_iterator(path)) if (!entry.is_directory()) {
        hash ^= entry.file_size() ^ std::chrono::duration_cast<std::chrono::seconds>(fs::last_write_time(entry).time_since_epoch()).count();
        hasFile = true;
    }
    return hasFile ? std::optional<int>(hash) : std::nullopt;
}
int main() {
    auto root = fs::temp_directory_path() / ("songcore-metadata-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path root; ~Cleanup() { std::error_code ec; fs::remove_all(root, ec); } } cleanup{root};
    try {
        fs::create_directories(root);
        check(!SongCore::Utils::DirectoryFingerprint(root), "empty directory fingerprint");
        check(!SongCore::Utils::DirectoryFingerprint(root / "missing"), "missing directory fingerprint");
        { std::ofstream file(root / "Info.dat", std::ios::binary); file << "\xef\xbb\xbf" << R"({"_version":"2.0.0","_songName":"test"})"; }
        SongCore::Utils::InfoDocument first(root);
        check(first.bytes.starts_with("{"), "UTF8 BOM was not removed");
        check(SongCore::Utils::DirectoryFingerprint(root) == reference(root), "fingerprint changed cache format");
        { std::ofstream file(root / "Info.dat"); file << R"({"version":"4.0.0"})"; }
        fs::create_directories(root / "nested");
        { std::ofstream file(root / "song.egg"); file << "audio"; }
        check(first.bytes.find("2.0.0") != std::string::npos, "Info snapshot changed while loading");
        SongCore::Utils::InfoDocument second(root);
        check(second.bytes.find("4.0.0") != std::string::npos, "next load did not read changed Info.dat");
        check(SongCore::Utils::DirectoryFingerprint(root) == reference(root), "fingerprint with audio and directories differs");
        { std::ofstream file(root / "info.dat"); file << "lowercase"; }
        check(SongCore::Utils::InfoDocument(root).bytes == "lowercase", "Info case precedence changed");
        { std::ofstream file(root / "info.dat", std::ios::binary); file.seekp(16 * 1024 * 1024); file.put('x'); }
        bool rejected = false;
        try { SongCore::Utils::InfoDocument oversized(root); } catch (...) { rejected = true; }
        check(rejected, "oversized metadata accepted");
        std::cout << "Startup metadata regression tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
