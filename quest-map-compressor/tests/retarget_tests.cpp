#include "virtual_library.hpp"
#include "virtual_map.hpp"
#include "restore.hpp"
#include "progress.hpp"
#include "work_error.hpp"
#include <miniz.h>
#include <vorbis/vorbisenc.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>

namespace {
using namespace qmc;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F&& action, const char* message) {
    try { action(); } catch (const std::exception&) { return; }
    throw std::runtime_error(message);
}
void write(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary); out << text; out.close(); check(bool(out), "fixture write failed");
}
std::string bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary); return {std::istreambuf_iterator<char>(in), {}};
}
struct Folder {
    fs::path path = fs::temp_directory_path() / ("qmc-retarget-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Folder() { fs::create_directories(path); }
    ~Folder() { std::error_code error; fs::remove_all(path, error); }
};
constexpr int songFrames = 48000 * 2 + 19;
void vorbisFixture(const fs::path& path, int frames = songFrames, int quietFrames = 0, float quality = .5f) {
    vorbis_info info; vorbis_info_init(&info); check(vorbis_encode_init_vbr(&info, 2, 44100, quality) == 0, "Vorbis fixture init");
    vorbis_comment comment; vorbis_comment_init(&comment);
    vorbis_dsp_state dsp; vorbis_analysis_init(&dsp, &info);
    vorbis_block block; vorbis_block_init(&dsp, &block);
    ogg_stream_state stream; ogg_stream_init(&stream, 789);
    std::ofstream output(path, std::ios::binary);
    ogg_page page;
    auto pageWrite = [&] { output.write(reinterpret_cast<char*>(page.header), page.header_len); output.write(reinterpret_cast<char*>(page.body), page.body_len); };
    ogg_packet a, b, c; vorbis_analysis_headerout(&dsp, &comment, &a, &b, &c);
    for (auto* packet : {&a, &b, &c}) ogg_stream_packetin(&stream, packet);
    while (ogg_stream_flush(&stream, &page)) pageWrite();
    std::uint32_t random = 1;
    for (int offset = 0; offset <= frames;) {
        const auto count = std::min(1024, frames - offset);
        if (count) {
            auto** pcm = vorbis_analysis_buffer(&dsp, count);
            for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < count; ++i) { random = 1664525 * random + 1013904223; pcm[ch][i] = offset + i < quietFrames ? 0.f : (float(random >> 8) / 16777216.f - .5f) * .8f; }
        }
        vorbis_analysis_wrote(&dsp, count);
        while (vorbis_analysis_blockout(&dsp, &block) == 1) {
            vorbis_analysis(&block, nullptr); vorbis_bitrate_addblock(&block);
            ogg_packet packet;
            while (vorbis_bitrate_flushpacket(&dsp, &packet)) { ogg_stream_packetin(&stream, &packet); while (ogg_stream_pageout(&stream, &page)) pageWrite(); }
        }
        if (!count) break;
        offset += count;
    }
    while (ogg_stream_flush(&stream, &page)) pageWrite();
    ogg_stream_clear(&stream); vorbis_block_clear(&block); vorbis_dsp_clear(&dsp); vorbis_comment_clear(&comment); vorbis_info_clear(&info);
}
std::vector<std::uint8_t> zipOf(const fs::path& source) {
    mz_zip_archive writer{};
    check(mz_zip_writer_init_heap(&writer, 0, 0), "ZIP fixture init");
    for (const auto& entry : fs::directory_iterator(source)) {
        const auto content = bytes(entry.path());
        check(mz_zip_writer_add_mem(&writer, reinterpret_cast<const char*>(entry.path().filename().u8string().c_str()), content.data(), content.size(), MZ_DEFAULT_LEVEL), "ZIP fixture add");
    }
    void* data = nullptr; std::size_t size = 0;
    check(mz_zip_writer_finalize_heap_archive(&writer, &data, &size), "ZIP fixture finalize");
    std::vector<std::uint8_t> result(static_cast<std::uint8_t*>(data), static_cast<std::uint8_t*>(data) + size);
    mz_free(data); mz_zip_writer_end(&writer);
    return result;
}


void makeMap(const fs::path& map, int frames = songFrames) {
    fs::create_directories(map);
    write(map / "Info.dat", R"({"_songName":"Test song","_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    write(map / "Expert.dat", R"({"_version":"2.0.0","_notes":[]})");
    vorbisFixture(map / "song.egg", frames, 0, .8f);
}
Options options(int kbps, const char* codec = "opus") {
    Options value; value.bitrateKbps = kbps; value.apply = true; value.codec = codec; return value;
}
std::string tagOf(const fs::path& song) {
    const auto info = inspect(song, true);
    return info.codec + ":" + std::to_string(info.previousTarget);
}
bool temporaries(const fs::path& map) {
    for (const auto& entry : fs::directory_iterator(map))
        if (entry.path().filename().string().ends_with(".tmp")) return true;
    return false;
}

void directTests(const fs::path& folder) {
    const auto map = folder / "map", pristine = folder / "pristine";
    makeMap(map);
    fs::copy(map, pristine, fs::copy_options::recursive);
    const auto song = map / "song.egg";
    const auto original = bytes(pristine / "song.egg");
    const auto originalKbps = inspect(song).bitrateKbps;
    if (originalKbps <= 215) throw std::runtime_error("Fixture bitrate too low: " + std::to_string(originalKbps));
    std::atomic_bool cancel{false};

    check(qmc::run(map, options(160), cancel).at("converted_audio") == 1, "First compression failed");
    check(tagOf(song) == "opus:160", "First compression target");
    const auto at160 = bytes(song);

    // Without the original nothing is ever re-encoded from the compressed copy.
    auto report = qmc::run(map, options(96), cancel);
    check(report.at("files")[0].at("reason") == "needs_original" && bytes(song) == at160, "Recoded a compressed copy");

    int asked = 0;
    RunHooks hooks;
    hooks.original = [&](const fs::path&, std::atomic_bool&) {
        ++asked;
        return std::vector<std::uint8_t>(original.begin(), original.end());
    };
    report = qmc::run(map, options(160), cancel, {}, hooks);
    check(asked == 0 && bytes(song) == at160, "Same setting downloaded again");

    // Lower: smaller, from the original.
    write(map / "song.egg.qmc-new.tmp", "interrupted");
    double reached = 0;
    hooks.stage = [&](bool downloading, double fraction) { if (!downloading) reached = fraction; };
    report = qmc::run(map, options(96), cancel, {}, hooks);
    check(report.at("converted_audio") == 1 && report.at("errors") == 0, "Lowering failed");
    check(tagOf(song) == "opus:96" && fs::file_size(song) < at160.size() && !temporaries(map), "Lowered result");
    check(report.at("saved_bytes").get<long long>() == static_cast<long long>(at160.size() - fs::file_size(song)), "Saved bytes");
    check(reached > .99, "Encoding fraction not reported");
    check(fs::exists(map / ".qmc-originals.json"), "Original notes lost");

    // Higher: grows again, still from the original.
    const auto at96 = bytes(song);
    qmc::run(map, options(192), cancel, {}, hooks);
    check(tagOf(song) == "opus:192" && fs::file_size(song) > at96.size(), "Raising failed");

    // Another codec.
    qmc::run(map, options(128, "vorbis"), cancel, {}, hooks);
    check(tagOf(song) == "vorbis:128", "Codec change failed");

    // Failures leave the song exactly as it is.
    const auto kept = bytes(song);
    auto failing = hooks;
    failing.original = [](const fs::path&, std::atomic_bool&) -> std::vector<std::uint8_t> {
        throw std::runtime_error("This map version is no longer on BeatSaver");
    };
    report = qmc::run(map, options(96), cancel, {}, failing);
    check(report.at("files")[0].at("status") == "kept" && report.at("errors") == 0 && bytes(song) == kept, "Missing original");
    failing.original = [](const fs::path&, std::atomic_bool&) -> std::vector<std::uint8_t> {
        throw RetryableError(WorkFailure::network, "offline");
    };
    report = qmc::run(map, options(96), cancel, {}, failing);
    check(report.at("retry_pending") == true && report.value("network_failed", false) && bytes(song) == kept, "Offline");
    vorbisFixture(folder / "short.egg", songFrames / 2);
    const auto wrong = bytes(folder / "short.egg");
    failing.original = [&](const fs::path&, std::atomic_bool&) { return std::vector<std::uint8_t>(wrong.begin(), wrong.end()); };
    report = qmc::run(map, options(96), cancel, {}, failing);
    check(report.at("files")[0].at("status") == "kept" && bytes(song) == kept, "Accepted another song");

    auto cancelling = hooks;
    cancelling.stage = [&](bool downloading, double) { if (!downloading) cancel = true; };
    qmc::run(map, options(96), cancel, {}, cancelling);
    check(bytes(song) == kept && !temporaries(map), "Cancel changed the song or left a temporary");
    cancel = false;

    // A setting at or above the original puts the original back, byte for byte.
    report = qmc::run(map, options(320), cancel, {}, hooks);
    check(originalKbps <= 352 ? report.at("files")[0].at("reason") == "original_restored" : report.at("converted_audio") == 1,
          "Original not restored");
    if (originalKbps <= 352)
        check(bytes(song) == original && !fs::exists(map / ".qmc-originals.json"), "Original differs");
}

void libraryTests(const fs::path& folder) {
    const auto root = folder / "library", originals = folder / "originals";
    std::vector<std::string> names{"a", "b", "c", "d"};
    for (const auto& name : names) {
        makeMap(root / name, songFrames + 100 * static_cast<int>(name[0] - 'a'));
        fs::create_directories(originals);
        fs::copy(root / name, originals / name, fs::copy_options::recursive);
    }
    std::atomic_bool cancel{false};
    std::map<std::string, std::vector<std::uint8_t>> served;
    for (const auto& name : names) served[virtualmap::songZipUrl(mapHash(root / name))] = zipOf(originals / name);
    // The maps share their data files, so their hashes do too: any ZIP with the
    // right hash and a song of the wrong length must be refused per map.
    int downloads = 0;
    bool offline = false;
    const virtualmap::Fetch fetch = [&](const std::string& url, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        if (offline) throw RetryableError(WorkFailure::network, "offline");
        const auto found = served.find(url);
        if (found == served.end()) return {};
        ++downloads;
        return found->second;
    };
    ProgressBoard board;
    virtualmap::Conversion conversion{virtualmap::Mode::local, {}, options(160)};
    conversion.board = &board;
    virtualmap::Ledger ledger(folder / "ledger.json");
    const auto pass = [&] {
        ledger.beginFullPass();
        return virtualmap::keepConverted({root}, ledger, conversion, fetch, cancel, {}, std::chrono::seconds(0));
    };
    auto report = pass();
    check(report.at("converted") == 4 && downloads == 0, "First pass");
    check(board.snapshot(10).finished == 4 && board.snapshot(10).total == 4 && !board.snapshot(10).active, "Board after pass");

    conversion.audio = options(96);
    const auto folders = virtualmap::mapFolders({root}, cancel);
    const auto plan = virtualmap::planConversion(folders, conversion, cancel);
    check(plan.download == 4 && plan.encode == 0 && plan.items.size() == 4 && plan.savedBytes > 0 && plan.downloadBytes > 0, "Plan");
    check(plan.items[0].name == "Test song" && plan.items[0].weight > 1.9, "Plan item");

    // Offline: give up after a few songs instead of timing out on all of them.
    offline = true;
    report = pass();
    check(report.at("offline") == true && report.at("retry_pending") == true && ledger.fullPass(), "Offline pass");
    check(report.at("maps") == 3, "Did not stop after three network failures");
    offline = false;

    // A map that is gone from the server keeps what it has.
    served.erase(served.begin());
    report = pass();
    check(report.at("errors") == 0, "Retarget pass errors");
    std::size_t lowered = 0, untouched = 0;
    for (const auto& name : names) (tagOf(root / name / "song.egg") == "opus:96" ? lowered : untouched)++;
    check(lowered + untouched == 4 && untouched >= 1 && report.at("not_published") == static_cast<long long>(untouched), "Retarget pass");
    check(board.snapshot(10).kept == untouched, "Kept maps not shown");

    // Outside a whole-library pass nothing is downloaded.
    conversion.audio = options(128);
    makeMap(root / "a");
    const auto before = downloads;
    fs::last_write_time(root / "b", fs::file_time_type::clock::now() + std::chrono::hours(1));
    virtualmap::keepConverted({root}, ledger, conversion, fetch, cancel, {}, std::chrono::seconds(0));
    check(downloads == before, "Downloaded without being asked");
}

void boardTests() {
    ProgressBoard board;
    auto now = ProgressBoard::Clock::time_point{};
    std::vector<BoardItem> items;
    for (int i = 0; i < 6; ++i) items.push_back({std::to_string(i), "song", 100});
    board.begin(items);
    board.tick(now, false);
    for (int i = 0; i < 3; ++i) {
        check(!board.snapshot(10).etaSeconds, "Estimate without data");
        board.update(std::to_string(i), Work::encoding, .5);
        now += std::chrono::seconds(10); board.tick(now, false);
        board.finish(std::to_string(i), i == 2 ? Work::failed : Work::done, 1000);
    }
    auto state = board.snapshot(10);
    check(state.finished == 3 && state.failed == 1 && state.savedBytes == 3000 && std::abs(state.fraction - .5) < 1e-9, "Counts");
    check(state.etaSeconds && std::abs(*state.etaSeconds - 30) < 1, "Estimate");
    // Paused time does not count.
    now += std::chrono::hours(1); board.tick(now, true);
    now += std::chrono::seconds(1); board.tick(now, true);
    check(std::abs(*board.snapshot(10).etaSeconds - 30) < 1, "Pause counted");
    board.update("4", Work::downloading);
    state = board.snapshot(2);
    check(state.current && state.current->key == "4" && state.rows.size() == 2 && state.rows[0].key == "4" &&
          state.rows[1].key == "3" && state.hiddenRows == 4, "Row order");
    const auto revision = state.revision;
    board.update("4", Work::downloading, .2);
    check(board.snapshot(2).revision == revision, "Revision changes with progress only");
    board.finish("unknown", Work::done, 5);
    check(board.snapshot(10).savedBytes == 3005 && board.snapshot(10).finished == 3, "Unlisted map");
}
}

int main() {
    try {
        Folder folder;
        boardTests();
        directTests(folder.path / "direct");
        libraryTests(folder.path / "library");
        std::cout << "Retarget and progress tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
}
