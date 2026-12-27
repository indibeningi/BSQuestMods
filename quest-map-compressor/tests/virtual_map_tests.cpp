#include "virtual_map.hpp"
#include "virtual_library.hpp"
#include "map_codec.hpp"
#include "memory_audio.hpp"
#include "restore.hpp"
#include "restore_library.hpp"
#include "work_error.hpp"
#include <miniz.h>
#include <vorbis/vorbisenc.h>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cmath>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#if __has_include("../../songcore-fast/include/Utils/OggDuration.hpp")
#include "../../songcore-fast/include/Utils/OggDuration.hpp"
#define QMC_HAS_SONGCORE_PARSER 1
#endif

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
    fs::path path = fs::temp_directory_path() / ("qmc-virtual-tests-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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

void codecTests(const fs::path& folder) {
    const std::string plain = R"({"_version":"2.0.0","_notes":[{"_time":1.5,"_lineIndex":1,"_lineLayer":0,"_type":0,"_cutDirection":1}]})";
    const auto packed = codec::compress(plain);
    check(codec::isCompressed(packed) && !codec::isCompressed(plain), "Frame magic");
    check(codec::decompress(packed) == plain, "Round trip");
    check(codec::decompress(codec::compress("")).empty(), "Empty round trip");
    rejects([&] { codec::decompress(packed + "x"); }, "Trailing bytes accepted");
    rejects([&] { codec::decompress(std::string_view(packed).substr(0, packed.size() - 1)); }, "Truncation accepted");
    rejects([&] { auto bad = packed; bad[bad.size() - 6] ^= 1; codec::decompress(bad); }, "Corruption accepted");
    rejects([&] { codec::decompress(packed, 4); }, "Limit ignored");
    write(folder / "plain.dat", plain);
    write(folder / "packed.dat", packed);
    check(codec::readMapFile(folder / "plain.dat") == plain && codec::readMapFile(folder / "packed.dat") == plain, "Transparent read");
    check(!codec::isCompressedFile(folder / "plain.dat") && codec::isCompressedFile(folder / "packed.dat"), "File detection");
}

void mapTests(const fs::path& folder) {
    const auto map = folder / "map", original = folder / "original";
    fs::create_directory(map);
    std::string notes = R"({"_version":"2.0.0","_notes":[)";
    for (int i = 0; i < 2000; ++i)
        notes += (i ? "," : "") + std::string(R"({"_time":)") + std::to_string(i) + R"(,"_lineIndex":1,"_lineLayer":0,"_type":0,"_cutDirection":1})";
    notes += "]}";
    write(map / "Info.dat", R"({"_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"},{"_beatmapFilename":"Expert.dat"}]}]})");
    write(map / "Expert.dat", notes);
    write(map / "OtherMod.dat", notes);
    write(map / "cover.png", "cover");
    vorbisFixture(map / "song.egg");
    fs::copy(map, original, fs::copy_options::recursive);
    const auto hash = mapHash(map);
    std::atomic_bool cancel{false};

    const auto packed = virtualmap::compressData(map, cancel);
    check(packed.files == 1 && packed.bytes > static_cast<std::int64_t>(notes.size() / 2), "Data not compressed");
    check(codec::isCompressedFile(map / "Expert.dat"), "Difficulty not compressed");
    check(bytes(map / "OtherMod.dat") == notes && bytes(map / "Info.dat") == bytes(original / "Info.dat"), "Unrelated files changed");
    check(mapHash(map) == hash, "Compression changed the map hash");
    check(virtualmap::compressData(map, cancel).files == 0, "Compression is not idempotent");

    rejects([&] { virtualmap::removeSong(map, std::string(40, '0'), cancel); }, "Unverified map lost its audio");
    check(bytes(map / "song.egg") == bytes(original / "song.egg"), "Rejected removal changed the song");
    const auto removed = virtualmap::removeSong(map, hash, cancel);
    check(removed.files == 1 && removed.bytes > 0, "Song not removed");
    const auto marker = virtualmap::readMarker(map / "song.egg");
    check(marker && marker->mapHash == hash && marker->rate == 44100 && marker->channels == 2 && marker->samples == songFrames, "Marker content");
    check(fs::file_size(map / "song.egg") < 1024, "Marker too large");
    check(!virtualmap::readMarker(original / "song.egg") && !isOpus(map / "song.egg"), "Marker detection");
#ifdef QMC_HAS_SONGCORE_PARSER
    check(std::abs(SongCore::Utils::ReadOggDuration(map / "song.egg") - float(songFrames) / 44100) < 0.001f, "SongCore reads a different duration");
    check(std::abs(SongCore::Utils::ReadOggDuration(original / "song.egg") - float(songFrames) / 44100) < 0.001f, "Fixture duration");
#else
    std::cout << "SongCore parser not available; duration check skipped\n";
#endif
    check(virtualmap::removeSong(map, hash, cancel).files == 0, "Removal is not idempotent");

    const auto tampered = folder / "tampered";
    fs::copy(original, tampered, fs::copy_options::recursive);
    write(tampered / "Expert.dat", "{}");
    const auto offering = [&](const fs::path& source) {
        return virtualmap::Fetch([&, zip = zipOf(source)](const std::string& url, std::size_t, std::atomic_bool&) {
            return url == virtualmap::songZipUrl(hash) ? zip : std::vector<std::uint8_t>();
        });
    };
    const auto refused = restoreLibraries({map}, {}, offering(tampered), cancel);
    check(refused["lost"] == 1 && refused["safe_to_uninstall"] == false && virtualmap::readMarker(map / "song.egg").has_value(),
          "ZIP of another version accepted");
    virtualmap::compressData(map, cancel);
    const auto restored = restoreLibraries({map}, {}, offering(original), cancel);
    check(restored["restored_audio"] == 1 && restored["data_files"] == 1 && restored["safe_to_uninstall"] == true, "Song not restored");
    check(bytes(map / "song.egg") == bytes(original / "song.egg"), "Song differs after restore");
    check(bytes(map / "Expert.dat") == notes, "Difficulty differs after expanding");
    virtualmap::compressData(map, cancel);
    check(virtualmap::expandData(map, cancel).files == 1, "Data not expanded");
    check(bytes(map / "Expert.dat") == notes, "Difficulty differs after expanding");
    for (const auto& entry : fs::directory_iterator(map)) check(!entry.path().filename().string().ends_with(".qmc-tmp"), "Temporary left behind");
}

void audioTests(const fs::path& folder) {
    const auto source = folder / "audio.egg";
    vorbisFixture(source);
    const auto content = bytes(source);
    const auto data = std::make_shared<const std::vector<std::uint8_t>>(content.begin(), content.end());
    const auto info = inspectMemoryAudio(data);
    check(info.frames == songFrames && info.channels == 2 && info.rate == 44100, "Memory geometry");
    std::vector<float> whole;
    decodeMemoryChunks(data, 1u << 26, [&](std::vector<float> block, std::size_t offset) {
        check(offset == whole.size(), "Block offset");
        whole.insert(whole.end(), block.begin(), block.end());
    });
    check(whole.size() == std::size_t(songFrames) * 2, "Decoded length");
    auto stream = openMemoryStream(data, {4096, 4, 0});
    std::vector<float> out(2048);
    stream->read(out);
    check(std::equal(out.begin(), out.end(), whole.begin()), "Stream start differs from full decode");
    stream->seek(50000);
    for (int i = 0; i < 500 && stream->bufferedFrames() < 1024; ++i) { stream->requestAudio(); std::this_thread::sleep_for(std::chrono::milliseconds(2)); }
    stream->read(out);
    check(std::equal(out.begin(), out.end(), whole.begin() + 100000), "Stream seek differs from full decode");
    stream->retire();
    rejects([&] { inspectMemoryAudio(std::make_shared<const std::vector<std::uint8_t>>(200, 1)); }, "Garbage accepted");
}

void previewTests(const fs::path& folder) {
    const auto window = [](double start, double duration, double song, double wantStart, double wantLength) {
        const auto got = virtualmap::previewWindow(start, duration, song);
        check(std::abs(got.start - wantStart) < 1e-9 && std::abs(got.length - wantLength) < 1e-9, "Preview window");
    };
    static_assert(virtualmap::maximumPreviewSeconds == 27);
    window(49, 15, 200, 49, 15);
    window(0, 676767, 300, 0, 27);       // real libraries contain absurd durations
    window(902, 15, 100, 85, 15);        // and start times past the end
    window(-1, 0, 8, 0, 8);              // unset duration, song shorter than it
    window(std::nan(""), 12, 300, 0, 12);

    const auto map = folder / "preview-map", original = folder / "preview-original";
    fs::create_directories(map);
    write(map / "Info.dat", R"({"_songFilename":"song.egg","_previewStartTime":3,"_previewDuration":2,"_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    write(map / "Expert.dat", "{\"_notes\":[]}");
    vorbisFixture(map / "song.egg", 44100 * 40, 44100 * 3);
    fs::copy(map, original);
    std::atomic_bool cancel{false};
    const auto hash = mapHash(map, &cancel);
    const auto removed = virtualmap::removeSong(map, hash, cancel);
    const auto preview = map / virtualmap::previewName(hash);
    check(virtualmap::previewName(hash).starts_with(virtualmap::previewPrefix) && isOpus(preview), "Missing preview excerpt");
    check(std::abs(inspectOpus(preview).seconds - 2) < 0.05, "Preview length");
    const auto pcm = decodeOpus(preview, 32 << 20);
    double energy = 0;
    for (std::size_t i = 0; i < 48000; ++i) energy += double(pcm[i]) * pcm[i];
    check(std::sqrt(energy / 48000) > 0.1, "Preview does not start at the preview time");
    check(removed.bytes == static_cast<std::int64_t>(fs::file_size(original / "song.egg") - fs::file_size(map / "song.egg") - fs::file_size(preview)),
          "Reported saving ignores the preview");
    restoreLibraries({map}, {}, [zip = zipOf(original)](const std::string&, std::size_t, std::atomic_bool&) { return zip; }, cancel);
    check(!fs::exists(preview) && bytes(map / "song.egg") == bytes(original / "song.egg"), "Restore left the preview behind");
}
// Stands for the platform image codec.
const std::vector<std::uint8_t> jpg{0xff, 0xd8, 0xff, 0xe0, 1, 2, 3};
const virtualmap::CoverEncoder encoder = [](std::span<const std::uint8_t> image) {
    check(image.size() > 64 * 1024, "A small cover was re-encoded");
    return jpg;
};
const virtualmap::Conversion streaming{virtualmap::Mode::streaming, encoder, {}};
// Answers for one published version: its metadata and its ZIP.
virtualmap::Fetch publishing(const std::string& hash, std::vector<std::uint8_t> zip, std::atomic_int* zips = nullptr) {
    return [hash, zip = std::move(zip), zips](const std::string& url, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        if (url.starts_with("https://api.beatsaver.com/maps/hash/")) {
            const auto map = nlohmann::json{{"versions", {{{"hash", hash}, {"downloadURL", virtualmap::songZipUrl(hash)}}}}};
            const auto asked = url.substr(36);
            nlohmann::json body = map;
            if (asked.find(',') != std::string::npos) {
                body = nlohmann::json::object();
                for (std::size_t at = 0; at < asked.size(); at += 41) body[asked.substr(at, 40)] = asked.substr(at, 40) == hash ? map : nlohmann::json();
            }
            const auto text = body.dump();
            return {text.begin(), text.end()};
        }
        check(url == virtualmap::songZipUrl(hash), "Unexpected download");
        if (zips) ++*zips;
        return zip;
    };
}
void libraryTests(const fs::path& folder) {
    const auto root = folder / "library", source = folder / "server";
    fs::create_directories(source);
    write(source / "Info.dat", R"({"_songFilename":"song.egg","_coverImageFilename":"cover.png","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    std::string notes = R"({"_version":"2.0.0","_notes":[)";
    for (int i = 0; i < 500; ++i) notes += (i ? "," : "") + std::string(R"({"_time":)") + std::to_string(i) + R"(,"_type":0})";
    write(source / "Expert.dat", notes + "]}");
    write(source / "cover.png", std::string("\x89PNG") + std::string(100000, 'c'));
    vorbisFixture(source / "song.egg");
    const auto hash = mapHash(source);
    fs::create_directories(root);
    fs::copy(source, root / "online", fs::copy_options::recursive);
    fs::copy(source, root / "offline-only", fs::copy_options::recursive);
    write(root / "offline-only" / "Expert.dat", "{\"_version\":\"2.0.0\",\"_notes\":[],\"extra\":\"" + std::string(500, 'a') + "\"}");
    std::atomic_int zips{0};
    const auto server = publishing(hash, zipOf(source), &zips);
    std::atomic_bool cancel{false};
    const auto made = virtualmap::convert({root}, streaming, server, cancel);
    check(made["errors"] == 0 && made["maps"] == 2 && made["songs"] == 1 && made["covers"] == 2 && made["not_published"] == 1 && made["data_files"] == 2, "Virtualize summary");
    check(virtualmap::readMarker(root / "online" / "song.egg").has_value(), "Published map kept its audio");
    check(bytes(root / "offline-only" / "song.egg") == bytes(source / "song.egg"), "Unpublished map lost its audio");
    check(zips == 0, "Virtualizing downloaded audio");
    // The recompressor and "restore originals" must not treat a marker as audio.
    std::vector<ScanError> scanErrors;
    const auto scanned = discover(root, &scanErrors, &cancel);
    check(scanErrors.empty() && scanned.size() == 2, "Virtual map scan");
    for (const auto& map : scanned)
        check(map.audio.empty() == (map.directory.filename() == "online"), "Marker listed as audio");
    check(virtualmap::downloadSong(hash, server, cancel).size() == fs::file_size(source / "song.egg"), "Song download");
    // The game holds an audio-load lease while it waits for a song, so fetching
    // one must never pause for "no audio loading". The second server also takes
    // the fallback for a ZIP that is not at the usual address.
    virtualmap::Fetch moved = [&](const std::string& url, std::size_t maximum, std::atomic_bool& stop) -> std::vector<std::uint8_t> {
        static std::atomic_int misses{0};
        if (url == virtualmap::songZipUrl(hash) && misses++ == 0) return {};
        return server(url, maximum, stop);
    };
    {
        auto loading = holdAudioLoad();
        auto download = std::async(std::launch::async, [&] {
            const auto song = std::make_shared<const std::vector<std::uint8_t>>(virtualmap::downloadSong(hash, moved, cancel));
            virtualmap::writePreview(root / "online", hash, song, cancel);
            return song->size();
        });
        const bool finished = download.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        loading.reset();
        check(finished, "Song download waited for the audio load that requested it");
        check(download.get() == fs::file_size(source / "song.egg"), "Song download during a load");
    }
    const auto undone = restoreLibraries({root}, {}, server, cancel);
    check(undone["errors"] == 0 && undone["safe_to_uninstall"] == true && undone["restored_audio"] == 1 && undone["covers"] == 1 && undone["data_files"] == 2, "Restore summary");
    for (const auto* name : {"Info.dat", "Expert.dat", "cover.png", "song.egg"})
        check(bytes(root / "online" / name) == bytes(source / name), "Map differs after the round trip");
    virtualmap::Fetch offline = [](const std::string&, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> { throw std::runtime_error("offline"); };
    const auto failed = virtualmap::convert({root}, streaming, offline, cancel);
    check(failed["songs"] == 0 && failed["retry_pending"] == true && bytes(root / "online" / "song.egg") == bytes(source / "song.egg"), "Audio removed without verification");
}

// The other mode: everything stays on the headset, recompressed.
void localTests(const fs::path& folder) {
    const auto root = folder / "local-library", source = folder / "local-server";
    fs::create_directories(source);
    fs::create_directories(root);
    write(source / "Info.dat", R"({"_songFilename":"song.egg","_coverImageFilename":"cover.png","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    std::string notes = R"({"_version":"2.0.0","_notes":[)";
    for (int i = 0; i < 500; ++i) notes += (i ? "," : "") + std::string(R"({"_time":)") + std::to_string(i) + R"(,"_type":0})";
    write(source / "Expert.dat", notes + "]}");
    write(source / "cover.png", std::string("\x89PNG") + std::string(100000, 'c'));
    vorbisFixture(source / "song.egg", 44100 * 6);
    const auto hash = mapHash(source);
    const auto server = publishing(hash, zipOf(source));
    std::atomic_bool cancel{false};
    fs::copy(source, root / "mine", fs::copy_options::recursive);
    fs::copy(source, root / "was-streamed", fs::copy_options::recursive);
    virtualmap::removeSong(root / "was-streamed", hash, cancel);
    virtualmap::Conversion local{virtualmap::Mode::local, encoder, {}};
    local.audio.bitrateKbps = 96;
    const auto made = virtualmap::convert({root}, local, server, cancel);
    check(made["errors"] == 0 && made["maps"] == 2 && made["converted"] == 2 && made["restored"] == 1 &&
          made["covers"] == 2 && made["data_files"] == 2 && made["songs"] == 0, "Local summary");
    for (const auto* name : {"mine", "was-streamed"}) {
        const auto map = root / name;
        check(isOpus(map / "song.egg") && !fs::exists(map / virtualmap::previewName(hash)), "Local song is not compressed audio");
        check(codec::isCompressedFile(map / "Expert.dat") && bytes(map / "cover.png") == std::string(jpg.begin(), jpg.end()) &&
              mapHash(map) == hash, "Local data or cover");
    }
    const auto again = virtualmap::convert({root}, local, server, cancel);
    check(again["converted"] == 0 && again["restored"] == 0 && again["covers"] == 0 && again["errors"] == 0, "Local pass is not idempotent");
    // Switching to streaming works on recompressed songs too.
    const auto streamed = virtualmap::convert({root}, streaming, server, cancel);
    check(streamed["errors"] == 0 && streamed["songs"] == 2 && fs::exists(root / "mine" / virtualmap::previewName(hash)), "Local to streaming");
    // A new map follows whatever mode is chosen.
    virtualmap::Ledger ledger(folder / "local-state.json");
    ledger.baseline({root}, cancel);
    fs::copy(source, root / "new", fs::copy_options::recursive);
    const auto added = virtualmap::keepConverted({root}, ledger, local, server, cancel, {}, std::chrono::seconds(0));
    check(added["maps"] == 1 && added["converted"] == 1 && isOpus(root / "new" / "song.egg"), "New map in local mode");
    // Downloading a streamed song back can fail for now; it must be retried.
    virtualmap::Fetch offline = [](const std::string&, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        throw RetryableError(WorkFailure::network, "offline");
    };
    ledger.beginFullPass();
    const auto failed = virtualmap::keepConverted({root}, ledger, local, offline, cancel, {}, std::chrono::seconds(0));
    check(failed["retry_pending"] == true && ledger.pending({root}, std::chrono::seconds(0), cancel).size() == 2, "Failed download forgotten");
    // A song already at or below the chosen bitrate is not touched.
    const auto quiet = folder / "small-library";
    fs::create_directories(quiet);
    fs::copy(source, quiet / "small", fs::copy_options::recursive);
    vorbisFixture(quiet / "small" / "song.egg", 44100 * 6, 0, .1f);
    const auto small = bytes(quiet / "small" / "song.egg");
    check(defaultBitrateKbps == 128 && inspect(quiet / "small" / "song.egg").bitrateKbps <= 128, "Low bitrate fixture");
    const virtualmap::Conversion standard{virtualmap::Mode::local, encoder, {}};
    const auto untouched = virtualmap::convert({quiet}, standard, server, cancel);
    check(untouched["converted"] == 0 && untouched["errors"] == 0 && bytes(quiet / "small" / "song.egg") == small, "Low bitrate song recompressed");
    // An encoder that cannot help leaves the original cover alone.
    fs::copy(source, root / "kept", fs::copy_options::recursive);
    local.cover = [](std::span<const std::uint8_t>) { return std::vector<std::uint8_t>(); };
    virtualmap::convert({root}, local, server, cancel);
    check(bytes(root / "kept" / "cover.png") == bytes(source / "cover.png"), "Cover lost");
}

// Round trip over copies of real maps. The mock server serves ZIPs made from the
// originals, so nothing is downloaded and every byte can be compared.
void realMaps(const fs::path& source) {
    Folder folder;
    const auto root = folder.path / "library";
    fs::create_directories(root);
    std::map<std::string, std::vector<std::uint8_t>> zips;
    std::vector<fs::path> originals;
    std::uintmax_t before = 0, after = 0, previews = 0;
    auto size = [](const fs::path& directory) {
        std::uintmax_t total = 0;
        for (const auto& entry : fs::recursive_directory_iterator(directory)) if (entry.is_regular_file()) total += entry.file_size();
        return total;
    };
    for (const auto& entry : fs::directory_iterator(source)) {
        if (!entry.is_directory()) continue;
        originals.push_back(entry.path());
        fs::copy(entry.path(), root / entry.path().filename(), fs::copy_options::recursive);
        zips[mapHash(entry.path())] = zipOf(entry.path());
        before += size(entry.path());
    }
    virtualmap::Fetch server = [&](const std::string& url, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        const std::string api = "https://api.beatsaver.com/maps/hash/";
        auto entry = [&](const std::string& hash) {
            return zips.contains(hash) ? nlohmann::json{{"versions", {{{"hash", hash}, {"downloadURL", virtualmap::songZipUrl(hash)}}}}} : nlohmann::json();
        };
        if (url.starts_with(api)) {
            const auto asked = url.substr(api.size());
            nlohmann::json body = entry(asked.substr(0, 40));
            if (asked.find(',') != std::string::npos) {
                body = nlohmann::json::object();
                for (std::size_t at = 0; at < asked.size(); at += 41) body[asked.substr(at, 40)] = entry(asked.substr(at, 40));
            }
            const auto text = body.dump();
            return {text.begin(), text.end()};
        }
        const auto name = url.substr(url.rfind('/') + 1);
        return zips.at(name.substr(0, 40));
    };
    std::atomic_bool cancel{false};
    const auto began = std::chrono::steady_clock::now();
    const auto made = virtualmap::convert({root}, {}, server, cancel);
    const auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    std::cout << made.dump(1).substr(0, 1500) << '\n';
    check(made["errors"] == 0 && made["songs"] == originals.size(), "Real maps were not all converted");
    std::size_t opus = 0;
    for (const auto& original : originals) {
        const auto map = root / original.filename();
        check(mapHash(map) == mapHash(original), "Real map hash changed");
        const auto audio = songAudioPath(original);
        const auto content = bytes(audio);
        const auto data = std::make_shared<const std::vector<std::uint8_t>>(content.begin(), content.end());
        const auto info = inspectMemoryAudio(data);
        const auto marker = virtualmap::readMarker(songAudioPath(map));
        check(marker && marker->samples == info.frames && marker->rate == info.rate && marker->channels == info.channels, "Real marker geometry");
        const auto preview = map / virtualmap::previewName(marker->mapHash);
        check(isOpus(preview), "Real preview missing");
        previews += fs::file_size(preview);
#ifdef QMC_HAS_SONGCORE_PARSER
        const auto real = SongCore::Utils::ReadOggDuration(audio);
        check(real <= 0 || std::abs(SongCore::Utils::ReadOggDuration(songAudioPath(map)) - real) < 0.05f, "SongCore duration differs");
#endif
        std::size_t decoded = 0;
        decodeMemoryChunks(data, opusPcmLimit, [&](std::vector<float> block, std::size_t) { decoded += block.size(); });
        check(decoded == std::size_t(info.frames) * info.channels, "Real song did not decode completely");
        opus += isOpus(audio);
        after += size(map);
    }
    const auto undone = restoreLibraries({root}, {}, server, cancel);
    check(undone["errors"] == 0 && undone["restored_audio"] == originals.size(), "Real maps were not all restored");
    for (const auto& original : originals)
        for (const auto& entry : fs::recursive_directory_iterator(original))
            if (entry.is_regular_file() && entry.path().filename() != ".qmc-originals.json")
                check(bytes(entry.path()) == bytes(root / original.filename() / fs::relative(entry.path(), original)), "Real file differs after the round trip");
    std::cout << originals.size() << " real maps (" << opus << " Opus): " << before / 1048576.0 << " MiB -> " << after / 1048576.0
              << " MiB (" << previews / 1024 / originals.size() << " KiB of preview per map); virtualized in " << took << " s; restored byte for byte\n";
}

// New maps are converted on their own; what was already handled is left alone.
void ledgerTests(const fs::path& folder) {
    const auto root = folder / "auto-library", source = folder / "auto-source", state = folder / "streaming-state.json";
    fs::create_directories(root);
    fs::create_directories(source);
    write(source / "Info.dat", R"({"_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    write(source / "Expert.dat", "{\"_notes\":[]}");
    vorbisFixture(source / "song.egg");
    const auto hash = mapHash(source);
    bool offline = false;
    virtualmap::Fetch server = [&](const std::string&, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        if (offline) throw std::runtime_error("offline");
        const auto text = nlohmann::json{{"versions", {{{"hash", hash}, {"downloadURL", virtualmap::songZipUrl(hash)}}}}}.dump();
        return {text.begin(), text.end()};
    };
    std::atomic_bool cancel{false};
    const auto now = std::chrono::seconds(0);
    const auto converted = [&](const char* name) { return virtualmap::readMarker(root / name / "song.egg").has_value(); };
    fs::copy(source, root / "old");
    {
        // A lost or damaged record must never turn into converting everything.
        write(folder / "damaged.json", "{not json");
        for (const auto* name : {"missing.json", "damaged.json"}) {
            virtualmap::Ledger lost(folder / name);
            check(virtualmap::keepConverted({root}, lost, streaming, server, cancel, {}, now)["maps"] == 0 && !converted("old"),
                  "An unknown library was converted");
            check(virtualmap::Ledger(folder / name).pending({root}, now, cancel).empty(), "Lost record not rebuilt");
        }
    }
    {
        // Turned on by the switch: what is already there stays as it is.
        virtualmap::Ledger ledger(state);
        ledger.baseline({root}, cancel);
        ledger.save();
    }
    virtualmap::Ledger ledger(state);
    check(ledger.pending({root}, now, cancel).empty(), "Baseline not remembered");
    fs::copy(source, root / "new");
    check(ledger.pending({root}, std::chrono::hours(1), cancel).empty(), "A map still being written was picked up");
    offline = true;
    const auto failed = virtualmap::keepConverted({root}, ledger, streaming, server, cancel, {}, now);
    check(failed["retry_pending"] == true && !converted("new") && ledger.pending({root}, now, cancel).size() == 1,
          "An unreachable server must be retried");
    offline = false;
    const auto made = virtualmap::keepConverted({root}, ledger, streaming, server, cancel, {}, now);
    check(made["songs"] == 1 && made["maps"] == 1 && converted("new") && !converted("old"), "Only the new map is converted");
    check(ledger.pending({root}, now, cancel).empty(), "Converted map looked at again");
    // The button forgets everything, so the whole library is converted, and the
    // request survives restarts until it is really done.
    ledger.beginFullPass();
    ledger.save();
    check(virtualmap::Ledger(state).fullPass(), "Requested pass forgotten");
    offline = true;
    fs::copy(source, root / "later");
    virtualmap::keepConverted({root}, ledger, streaming, server, cancel, {}, now);
    check(virtualmap::Ledger(state).fullPass(), "Unfinished pass marked as done");
    offline = false;
    fs::remove_all(root / "later");
    const auto all = virtualmap::keepConverted({root}, ledger, streaming, server, cancel, {}, now);
    check(all["songs"] == 1 && converted("old") && !virtualmap::Ledger(state).fullPass(), "Full pass");
    check(virtualmap::Ledger(state).pending({root}, now, cancel).empty(), "Ledger not saved");
    // A broken map must not be retried for ever.
    fs::create_directories(root / "broken");
    write(root / "broken" / "Info.dat", R"({"_songFilename":"missing.egg","_difficultyBeatmapSets":[]})");
    check(virtualmap::keepConverted({root}, ledger, streaming, server, cancel, {}, now)["errors"] == 1, "Broken map not reported");
    check(ledger.pending({root}, now, cancel).empty(), "Broken map retried");
}
void cacheTests() {
    SongCache cache(250);
    std::atomic_int loads{0};
    auto loader = [&](std::size_t size) {
        return [&loads, size] { ++loads; std::this_thread::sleep_for(std::chrono::milliseconds(30)); return std::vector<std::uint8_t>(size, 1); };
    };
    SongCache::Bytes first, second;
    std::thread other([&] { first = cache.get("a", loader(100)); });
    second = cache.get("a", loader(100));
    other.join();
    check(loads == 1 && first == second && cache.songs() == 1, "Concurrent requests were not merged");
    cache.get("b", loader(100));
    cache.peek("a");
    cache.get("c", loader(100));
    check(cache.peek("a") && !cache.peek("b") && cache.peek("c") && cache.bytes() == 200, "Least recently used song not evicted");
    cache.get("big", loader(1000));
    check(cache.songs() == 1 && cache.bytes() == 1000, "Oversized newest song");
    rejects([&] { cache.get("bad", [] () -> std::vector<std::uint8_t> { throw std::runtime_error("offline"); }); }, "Failure swallowed");
    check(cache.get("bad", loader(10))->size() == 10, "Failure was cached");
}
// A map that closes the game is left alone instead of being retried for ever.
void guardTests(const fs::path& folder) {
    const auto root = folder / "guard-library", state = folder / "conversion-guard.json", map = root / "map";
    fs::create_directories(map);
    write(map / "Info.dat", R"({"_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})");
    std::string notes = "{\"_notes\":[";
    for (int i = 0; i < 400; ++i) notes += std::string(i ? "," : "") + "{\"_time\":1,\"_lineIndex\":2,\"_type\":1,\"_cutDirection\":1}";
    write(map / "Expert.dat", notes + "]}");
    vorbisFixture(map / "song.egg");
    std::atomic_bool cancel{false};
    check(!virtualmap::hasConvertedMaps({root, folder / "no-such-library"}, cancel), "Untouched map reported as converted");
    // Launches that never come back from this map.
    for (int launch = 0; launch < virtualmap::CrashGuard::limit; ++launch) {
        virtualmap::CrashGuard guard(state);
        check(!guard.blocked(map), "Blocked too early");
        guard.enter(map);
    }
    virtualmap::Fetch server = [](const std::string&, std::size_t, std::atomic_bool&) -> std::vector<std::uint8_t> {
        throw std::runtime_error("offline");
    };
    virtualmap::CrashGuard guard(state);
    check(guard.blocked(map), "Crashing map not remembered");
    virtualmap::Conversion conversion{virtualmap::Mode::local, {}, {}};
    conversion.guard = &guard;
    const auto before = bytes(map / "Expert.dat");
    const auto skipped = virtualmap::convert({root}, conversion, server, cancel);
    check(skipped["crash_skipped"] == 1 && bytes(map / "Expert.dat") == before, "Blocked map touched");
    guard.forget();
    const auto retried = virtualmap::convert({root}, conversion, server, cancel);
    check(retried["crash_skipped"] == 0 && retried["data_files"] == 1, "Forgotten map not converted");
    check(nlohmann::json::parse(bytes(state)).empty(), "A finished map stayed noted");
    check(virtualmap::hasConvertedMaps({root}, cancel), "Converted map not detected");
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string(argv[1]) == "--real") {
            // Map files are UTF-8, as on the headset.
            std::setlocale(LC_ALL, ".UTF-8");
            realMaps(argv[2]);
            return 0;
        }
        Folder folder;
        codecTests(folder.path);
        mapTests(folder.path);
        audioTests(folder.path);
        previewTests(folder.path);
        cacheTests();
        libraryTests(folder.path);
        localTests(folder.path);
        ledgerTests(folder.path);
        guardTests(folder.path);
        std::cout << "Virtual map tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
