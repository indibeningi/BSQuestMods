#include "SafeFile.hpp"
#include "PlaylistFileName.hpp"
#include <future>
#include <iostream>
#include <vector>
using namespace PlaylistCore::Files;
void check(bool result, const char* message) { if (!result) throw std::runtime_error(message); }
int main() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("playlist-safety-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code ec; fs::remove_all(path, ec); } } cleanup{root};
    try {
        fs::create_directories(root);
        const auto path = root / "list.bplist";
        check(WriteAtomic(path, "original"), "initial write failed");
        check(WriteAtomic(path, "replacement") && ReadText(path) == "replacement", "atomic replacement failed");
        std::vector<std::future<bool>> writes;
        std::string a(10000, 'a'), b(10000, 'b');
        for (int i = 0; i < 20; ++i) writes.push_back(std::async(std::launch::async, [&, i] { return WriteAtomic(path, i % 2 ? a : b); }));
        for (auto& write : writes) check(write.get(), "concurrent writer failed");
        auto contents = ReadText(path);
        check(contents == a || contents == b, "concurrent writes produced partial contents");
        check(!WriteAtomic(root / "missing/list.bplist", "data") && ReadText(path) == contents, "failed write damaged original");
        check(!WriteAtomic(root, "data") && fs::is_directory(root), "directory replaced");
        bool rejected = false;
        try { ReadText(path, 10); } catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "oversize playlist accepted");
        check(WriteAtomic(path, "\xef\xbb\xbf{}") && ReadText(path) == "{}", "UTF8 BOM not accepted");
        check(std::distance(fs::directory_iterator(root), fs::directory_iterator{}) == 1, "temporary files leaked");
        // Titles found on BeatSaver that are not file names.
        check(SafeFileTitle("vivid/stasis Map Pack") == "vivid_stasis Map Pack", "a slash must not become a folder");
        const std::string japanese = "\xe3\x81\x82";
        std::string longTitle;
        for (int i = 0; i < 100; ++i) longTitle += japanese;
        for (const std::string& title : {std::string("vivid/stasis Map Pack"), std::string("../../outside"), std::string(".hidden"),
                std::string("a\\b:c*d?e\"f<g>h|i\nj"), std::string(), std::string("..."), std::string("trailing. "), longTitle, std::string(400, 'x')}) {
            const auto name = SafeFileTitle(title);
            check(!name.empty() && name.size() <= 160 && name.front() != '.', "unusable file name");
            const auto file = root / (name + ".bplist");
            check(file.parent_path() == root && WriteAtomic(file, "{}") && ReadText(file) == "{}", "title cannot be saved");
            fs::remove(file);
        }
        check(SafeFileTitle(longTitle).size() % japanese.size() == 0, "a character was split");
        check(SafeFileTitle("BL- TECH RANKED 13-14 \xf0\x9f\x8c\x9f") == "BL- TECH RANKED 13-14 \xf0\x9f\x8c\x9f", "valid titles must not change");
        std::cout << "Atomic replacement, concurrency, failure preservation and bounded reads passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
