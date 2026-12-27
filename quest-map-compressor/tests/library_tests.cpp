// Whole-library passes: in parallel, stopped, resumed, short of space, undone
// and done again. Maps are copies of one fixture, so every byte can be compared.
#define main restore_tests_main
#include "restore_tests.cpp"
#undef main
#include "map_codec.hpp"
#include "map_files.hpp"
#include "result_cache.hpp"
#include <cstdlib>

namespace {
constexpr int maps = 12;
struct Library {
    fs::path root, original;
    std::string hash;
    std::vector<std::uint8_t> zip;
    std::map<std::string, std::string> files;
    fs::path map(int i) const { return root / ("map" + std::to_string(i)); }
    void fill() const { for (int i = 0; i < maps; ++i) fs::copy(original, map(i), fs::copy_options::recursive); }
    virtualmap::Fetch server() const {
        return [this](const std::string& url, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
            if (url == virtualmap::songZipUrl(hash)) return zip;
            const std::string api = "https://api.beatsaver.com/maps/hash/";
            if (!url.starts_with(api)) return {};
            const Json entry{{"versions", {{{"hash", hash}, {"downloadURL", virtualmap::songZipUrl(hash)}}}}};
            const auto text = (url.find(',') == std::string::npos ? entry : Json{{hash, entry}}).dump();
            return {text.begin(), text.end()};
        };
    }
    int untouched() const {
        int count = 0;
        for (int i = 0; i < maps; ++i) {
            bool same = true;
            for (const auto& [name, content] : files) same = same && bytes(map(i) / name) == content;
            for (const auto& entry : fs::directory_iterator(map(i))) same = same && files.contains(entry.path().filename().string());
            count += same;
        }
        return count;
    }
    int opus() const { int count = 0; for (int i = 0; i < maps; ++i) count += isOpus(map(i) / "song.egg"); return count; }
    int leftovers() const {
        int count = 0;
        for (const auto& entry : fs::recursive_directory_iterator(root)) count += isLeftover(entry.path().filename().string());
        return count;
    }
};
const auto now = std::chrono::seconds(0);

void singleMap(const Library& library, const fs::path& folder) {
    std::atomic_bool cancel{false};
    Options options;
    options.apply = true;
    const auto target = folder / "single";
    fs::copy(library.original, target, fs::copy_options::recursive);
    test::setCrashCheckpoint([&](std::string_view stage) { if (stage == "encoding") cancel = true; });
    auto report = run(target, options, cancel);
    test::setCrashCheckpoint({});
    check(report["cancelled"] == true && bytes(target / "song.egg") == library.files.at("song.egg") && !fs::exists(target / "song.egg.qmc-tmp"),
          "Cancelling left something behind");
    cancel = false;

    // A song that would not get smaller is not encoded on every pass.
    auto pointless = options;
    pointless.bitrateKbps = 144;
    pointless.minimumSaving = .6;
    unsigned blocks = 0;
    test::setCrashCheckpoint([&](std::string_view stage) { if (stage == "encoding") ++blocks; });
    report = run(target, pointless, cancel);
    check(blocks > 0 && report["files"][0].value("reason", std::string()) == "actual_saving_too_low", "Fixture did not attempt encoding");
    blocks = 0;
    report = run(target, pointless, cancel);
    test::setCrashCheckpoint({});
    check(blocks == 0 && report["files"][0].value("cached", false) && bytes(target / "song.egg") == library.files.at("song.egg"), "Encoded again");

    const auto audio = fs::canonical(target / "song.egg");
    cacheAudioResult(target, audio, options, {{"status", "skipped"}}, cancel);
    check(cachedAudioResult(target, audio, options, cancel).has_value(), "Cache did not reuse unchanged audio");
    const auto stamp = fs::last_write_time(audio);
    auto payload = bytes(audio);
    payload[0] ^= 1;
    write(audio, payload);
    fs::last_write_time(audio, stamp);
    check(!cachedAudioResult(target, audio, options, cancel), "Cache hid changed bytes with same size and timestamp");
    write(target / ".qmc-results.json", "{broken");
    check(!cachedAudioResult(target, audio, options, cancel), "Corrupt cache must be a miss");

    // Failing to write is about the headset, not about the song.
    bool transient = false;
    try { encodeOpus(library.original / "song.egg", folder / "missing" / "out.egg", 128, cancel); }
    catch (const RetryableError&) { transient = true; }
    check(transient, "A failed write was taken for a bad song");
}

void passes(const Library& library, const fs::path& folder) {
    std::atomic_bool cancel{false};
    ProgressBoard board;
    const auto guardFile = folder / "guard.json", state = folder / "state.json";
    virtualmap::Conversion local{virtualmap::Mode::local, {}, {}};
    local.board = &board;
    local.workers = 3;
    const auto pass = [&](virtualmap::Conversion conversion, const virtualmap::Fetch& fetch, bool full) {
        virtualmap::Ledger ledger(state);
        virtualmap::CrashGuard guard(guardFile);
        conversion.guard = &guard;
        if (full) { ledger.beginFullPass(); ledger.save(); }
        return virtualmap::keepConverted({library.root}, ledger, conversion, fetch, cancel, {}, now);
    };
    const auto finished = [&] { return !virtualmap::Ledger(state).fullPass(); };

    // Stopped half way: what is done stays, and nothing is left half done.
    std::atomic_int encoded{0};
    std::set<std::thread::id> threads;
    std::mutex mutex;
    test::setCrashCheckpoint([&](std::string_view stage) {
        if (stage == "created") { std::lock_guard lock(mutex); threads.insert(std::this_thread::get_id()); }
        if (stage == "renamed" && ++encoded == 5) cancel = true;
    });
    bool stopped = false;
    try { pass(local, library.server(), true); } catch (const std::exception&) { stopped = true; }
    test::setCrashCheckpoint({});
    check(stopped && threads.size() == 3, "Songs were not encoded in parallel");
    check(library.opus() >= 5 && library.opus() < maps && library.leftovers() == 0 && !finished(), "Stopped pass");
    const auto done = library.opus();
    cancel = false;
    auto report = pass(local, library.server(), false);
    check(report["converted"] == maps - done && report["errors"] == 0 && library.opus() == maps && finished(), "Resumed pass");
    check(board.snapshot(20).failed == 0 && Json::parse(bytes(guardFile)).empty(), "Guard or board after a pass");

    // Streaming and back: from the download straight to the new song.
    virtualmap::Conversion streaming{virtualmap::Mode::streaming, {}, {}};
    streaming.workers = 3;
    report = pass(streaming, library.server(), true);
    check(report["songs"] == maps && report["errors"] == 0, "To streaming");
    std::uintmax_t largest = 0;
    test::setCrashCheckpoint([&](std::string_view stage) {
        if (stage != "map_retarget") return;
        std::lock_guard lock(mutex);
        for (const auto& entry : fs::recursive_directory_iterator(library.root)) if (entry.is_regular_file()) largest = std::max(largest, entry.file_size());
    });
    report = pass(local, library.server(), true);
    test::setCrashCheckpoint({});
    check(report["restored"] == maps && report["converted"] == maps && report["errors"] == 0 && library.opus() == maps, "Back from streaming");
    check(largest && largest < library.files.at("song.egg").size(), "The original was written to disk to compress it again");
    for (const auto& entry : fs::recursive_directory_iterator(library.root))
        check(!entry.path().filename().string().starts_with(virtualmap::previewPrefix), "Preview left beside a local song");

    // Asked to restore, stopped, and compressed again: the player changed
    // their mind. Then restored for good.
    std::atomic_int downloads{0};
    const auto server = library.server();
    const virtualmap::Fetch interrupting = [&](const std::string& url, std::size_t maximum, std::atomic_bool& stop) {
        if (++downloads == 5) cancel = true;
        if (stop) throw std::runtime_error("cancelled");
        return server(url, maximum, stop);
    };
    RestoreOptions restore;
    restore.workers = 3;
    report = restoreLibraries({library.root}, restore, interrupting, cancel);
    cancel = false;
    check(report["cancelled"] == true && library.untouched() >= 1 && library.untouched() + library.opus() == maps && library.leftovers() == 0, "Stopped restore");
    report = pass(local, library.server(), true);
    check(report["errors"] == 0 && library.opus() == maps && finished(), "Compressing after a stopped restore");
    report = restoreLibraries({library.root}, restore, server, cancel);
    check(report["safe_to_uninstall"] == true && library.untouched() == maps, "Library differs from the original after restoring");

    // The game died with three maps in hand. Each gets its own chance.
    {
        virtualmap::CrashGuard guard(guardFile);
        const std::vector<fs::path> inHand{library.map(4), library.map(7), library.map(9)};
        guard.enter(inHand);
    }
    std::vector<fs::path> order;
    std::atomic_uint active{0}, alone{0};
    test::setCrashCheckpoint([&](std::string_view stage) {
        if (stage == "created" && ++active == 1) ++alone;
        if (stage == "renamed") --active;
    });
    report = pass(local, library.server(), true);
    test::setCrashCheckpoint({});
    check(report["converted"] == maps && alone >= 3 && Json::parse(bytes(guardFile)).empty(), "Suspects");

    // Maps noted while they were only being looked at are suspects too.
    virtualmap::CrashGuard guard(guardFile);
    guard.enter(library.map(2));
    guard.enter(library.map(2));
    virtualmap::Conversion looking = local;
    looking.guard = &guard;
    looking.audio.bitrateKbps = 96;
    const auto plan = virtualmap::planConversion(virtualmap::mapFolders({library.root}, cancel), looking, cancel);
    check(plan.items.size() == maps && plan.download == maps - 1 && guard.suspect(library.map(2)) && !guard.suspect(library.map(1)), "Planning a suspect");
    const auto undo = planRestore(virtualmap::mapFolders({library.root}, cancel), nullptr, cancel);
    check(undo.items.size() == maps && undo.songs == maps && undo.neededBytes > 0, "Restore plan");
}
}

int main() {
    try {
        Folder folder;
        Library library{folder.path / "library", folder.path / "original"};
        fs::create_directories(library.root);
        fs::create_directories(library.original);
        std::string notes = "{\"_notes\":[";
        for (int i = 0; i < 400; ++i) notes += std::string(i ? "," : "") + "{\"_time\":" + std::to_string(i) + "}";
        write(library.original / "Expert.dat", notes + "]}");
        write(library.original / "Info.dat", R"({"_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
        vorbisFixture(library.original / "song.egg");
        library.hash = mapHash(library.original);
        archive(library.original, folder.path / "original.zip");
        library.zip = blob(folder.path / "original.zip");
        for (const auto& entry : fs::directory_iterator(library.original)) library.files[entry.path().filename().string()] = bytes(entry.path());
        library.fill();
        singleMap(library, folder.path);
        passes(library, folder.path);
        std::cout << "Library tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
