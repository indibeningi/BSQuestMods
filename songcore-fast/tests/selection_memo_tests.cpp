#include "Utils/SelectionMemo.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
static void write(const fs::path& path, const char* text) { std::ofstream(path, std::ios::binary) << text; }
int main() {
    const auto root = fs::temp_directory_path() / ("songcore-memo-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    int result = 0;
    try {
        write(root / "info.dat", "{}"); write(root / "Easy.dat", "chart"); write(root / "song.ogg", "audio");
        const std::vector<fs::path> identity{root / "info.dat", root / "Easy.dat"};
        auto duration = identity; duration.push_back(root / "song.ogg");
        SongCore::Utils::SelectionMemo memo;
        check(!memo.Find(root), "an unverified map must not be trusted");
        auto remember = [&] {
            auto stamp = SongCore::Utils::SelectionMemo::Capture(root, identity, duration);
            check(stamp.has_value(), "stamp missing");
            memo.Remember(root, identity, duration, *stamp, "abc", 12.5f);
        };
        remember();
        auto known = memo.Find(root);
        check(known && known->first == "abc" && known->second == 12.5f, "unchanged map must be reused");
        for (const char* name : {"Easy.dat", "song.ogg"}) {
            remember();
            write(root / name, "changed content");
            check(!memo.Find(root), "a changed file must force verification");
        }
        remember();
        fs::last_write_time(root / "Easy.dat", fs::last_write_time(root / "Easy.dat") + std::chrono::milliseconds(5));
        check(!memo.Find(root), "a touched file must force verification");
        remember();
        fs::remove(root / "Easy.dat");
        check(!memo.Find(root), "a missing file must force verification");
        check(!SongCore::Utils::SelectionMemo::Capture(root, identity, duration), "missing files cannot be stamped");
        check(!SongCore::Utils::SelectionMemo::Capture(root, {}, {}), "no dependencies cannot be stamped");
        std::cout << "selection memo passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; result = 1; }
    fs::remove_all(root);
    return result;
}
