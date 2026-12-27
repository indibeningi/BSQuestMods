#include "compressor.hpp"
#include "virtual_map.hpp"
#include "restore.hpp"
#include "map_files.hpp"
#include "pcm_source.hpp"
#include "result_cache.hpp"
#include "work_error.hpp"
#include "vorbis_memory.hpp"
#include "retarget.hpp"
#include <mutex>
#include <unordered_map>
#include <vorbis/vorbisfile.h>
#include <vorbis/vorbisenc.h>
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <chrono>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace qmc {
using Json = nlohmann::json;
namespace {
// Compressing frees space, so it must keep working on an almost full headset:
// one unfinished song and this margin are all it needs.
constexpr std::uintmax_t reserveBytes = 16 * 1024 * 1024;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::string read(const fs::path& path) {
    require(fs::file_size(path) <= 128ULL * 1024 * 1024, "JSON exceeds 128 MiB limit");
    std::ifstream stream(path, std::ios::binary);
    require(bool(stream), "Cannot open JSON");
    std::ostringstream out; out << stream.rdbuf(); return out.str();
}
struct Decoder {
    OggVorbis_File value{};
    explicit Decoder(const fs::path& path) {
        FILE* file = nullptr;
#ifdef _WIN32
        file = _wfopen(path.c_str(), L"rb");
#else
        file = std::fopen(path.c_str(), "rb");
#endif
        require(file != nullptr, "Cannot open audio");
        if (ov_open(file, &value, nullptr, 0) != 0) {
            std::fclose(file); throw std::runtime_error("Not a valid Ogg Vorbis stream");
        }
    }
    ~Decoder() { ov_clear(&value); }
};
struct Encoder {
    vorbis_info info{}; vorbis_comment comment{};
    vorbis_dsp_state dsp{}; vorbis_block block{}; ogg_stream_state stream{};
    bool dspReady{}, blockReady{}, streamReady{};
    Encoder() { vorbis_info_init(&info); vorbis_comment_init(&comment); }
    ~Encoder() {
        if (streamReady) ogg_stream_clear(&stream);
        if (blockReady) vorbis_block_clear(&block);
        if (dspReady) vorbis_dsp_clear(&dsp);
        vorbis_comment_clear(&comment); vorbis_info_clear(&info);
    }
};
struct VorbisSource : PcmSource {
    OggVorbis_File& file;
    explicit VorbisSource(OggVorbis_File& value) : file(value) {
        require(ov_streams(&file) == 1, "Chained Ogg streams are unsupported");
        const auto* info = ov_info(&file, -1);
        require(info != nullptr, "Invalid audio format");
        channels = info->channels;
        rate = info->rate;
        frames = ov_pcm_total(&file, -1);
    }
    long read(float**& pcm) override {
        int link = 0;
        const long count = ov_read_float(&file, &pcm, 4096, &link);
        require(count >= 0, "Corrupt audio during decode");
        return count;
    }
};
fs::path localFile(const fs::path& directory, const std::string& filename) {
    const fs::path relative(filename);
    require(!relative.empty() && !relative.is_absolute() && !relative.has_root_name(), "Invalid map path");
    for (const auto& part : relative) require(part != "..", "Map path escapes directory");
    auto base = fs::canonical(directory), result = fs::canonical(directory / relative);
    auto rel = result.lexically_relative(base);
    require(!rel.empty() && *rel.begin() != ".." && fs::is_regular_file(result), "Map reference escapes directory");
    return result;
}
}

void encodeVorbis(PcmSource& source, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress) {
    require(source.channels >= 1 && source.channels <= 2, "Only mono/stereo supported");
    Encoder e;
    require(vorbis_encode_init(&e.info, source.channels, source.rate, -1, kbps * 1000L, -1) == 0, "Vorbis bitrate unsupported");
    // Stock libvorbis has no encoder effort/complexity setting. Use its full encoder.
    const auto target = std::to_string(kbps);
    vorbis_comment_add_tag(&e.comment, "QMC_TARGET_KBPS", target.c_str());
    require(vorbis_analysis_init(&e.dsp, &e.info) == 0, "Cannot initialize encoder"); e.dspReady = true;
    require(vorbis_block_init(&e.dsp, &e.block) == 0, "Cannot initialize block"); e.blockReady = true;
    require(ogg_stream_init(&e.stream, 0x514d4301) == 0, "Cannot initialize Ogg"); e.streamReady = true;
    OutputFile file(output);
    const auto writePage = [&](const ogg_page& page) {
        file.write(page.header, static_cast<std::size_t>(page.header_len));
        file.write(page.body, static_cast<std::size_t>(page.body_len));
    };
    ogg_packet h1{}, h2{}, h3{}; ogg_page page{};
    vorbis_analysis_headerout(&e.dsp, &e.comment, &h1, &h2, &h3);
    ogg_stream_packetin(&e.stream, &h1); ogg_stream_packetin(&e.stream, &h2); ogg_stream_packetin(&e.stream, &h3);
    while (ogg_stream_flush(&e.stream, &page)) writePage(page);
    std::int64_t decoded = 0;
    bool done = false;
    while (!done) {
        backgroundCheckpoint(cancel);
        float** pcm = nullptr;
        const long count = source.read(pcm);
        done = count == 0;
        decoded += count;
        if (progress && source.frames > 0 && count) progress(double(decoded) / double(source.frames));
        if (count) {
            auto** buffer = vorbis_analysis_buffer(&e.dsp, count);
            for (int c = 0; c < source.channels; ++c) std::copy_n(pcm[c], count, buffer[c]);
            QMC_CHECKPOINT("encoding");
        }
        vorbis_analysis_wrote(&e.dsp, count);
        while (vorbis_analysis_blockout(&e.dsp, &e.block) == 1) {
            vorbis_analysis(&e.block, nullptr); vorbis_bitrate_addblock(&e.block);
            ogg_packet packet{};
            while (vorbis_bitrate_flushpacket(&e.dsp, &packet)) {
                ogg_stream_packetin(&e.stream, &packet);
                while (ogg_stream_pageout(&e.stream, &page)) writePage(page);
            }
        }
    }
    while (ogg_stream_flush(&e.stream, &page)) writePage(page);
    file.finish();
}
void encodeVorbis(std::span<const std::uint8_t> vorbis, const fs::path& output, int kbps, std::atomic_bool& cancel,
                  const Fraction& progress) {
    backgroundCheckpoint(cancel);
    MemoryVorbis memory(vorbis);
    VorbisSource source(memory.file);
    encodeVorbis(source, output, kbps, cancel, progress);
}

SongPlan planSong(const AudioInfo& info, std::uintmax_t bytes, const Options& options) {
    const auto estimate = std::uintmax_t(info.seconds * options.bitrateKbps * 1000 / 8);
    if (info.previousTarget > 0) {
        // Compressed by this mod. A new setting is applied to the original
        // again, never to this copy: that would lose quality twice.
        if (info.previousTarget == options.bitrateKbps && info.codec == options.codec)
            return {SongAction::none, "already_processed", estimate};
        return {SongAction::retarget, "new_setting", estimate};
    }
    if (info.codec == "opus") return {SongAction::none, "already_opus", estimate};
    if (options.codec == "opus" && !opusPlaybackFits(info)) return {SongAction::none, "opus_playback_memory_limit", estimate};
    if (info.bitrateKbps <= options.bitrateKbps * 1.10 || estimate >= bytes * (1 - options.minimumSaving))
        return {SongAction::none, "bitrate_or_saving_too_low", estimate};
    return {SongAction::encode, "", estimate};
}

std::vector<fs::path> audioFiles(const fs::path& directory) {
    auto info = directory / "Info.dat";
    if (!fs::exists(info)) info = directory / "info.dat";
    const auto data = Json::parse(read(info));
    std::vector<fs::path> files;
    if (data.contains("_songFilename")) files.push_back(localFile(directory, data.at("_songFilename").get<std::string>()));
    else {
        const auto& audio = data.at("audio");
        files.push_back(localFile(directory, audio.at("songFilename").get<std::string>()));
        try {
            const auto preview = audio.value("previewFilename", std::string());
            if (!preview.empty()) if (const auto path = localFile(directory, preview); path != files.front()) files.push_back(path);
        } catch (const std::exception&) {}  // the map plays without it
    }
    return files;
}
fs::path songAudioPath(const fs::path& directory) { return audioFiles(directory).front(); }

AudioInfo inspect(const fs::path& file, bool decode, std::atomic_bool* backgroundCancel) {
    if (backgroundCancel) backgroundCheckpoint(*backgroundCancel);
    if (isOpus(file)) return inspectOpus(file, decode, backgroundCancel);
    Decoder decoder(file); auto* d = &decoder.value;
    require(ov_streams(d) == 1, "Chained Ogg streams are unsupported");
    auto* vi = ov_info(d, -1);
    require(vi && vi->rate > 0 && vi->channels > 0, "Invalid audio format");
    AudioInfo info;
    info.channels = vi->channels; info.sampleRate = vi->rate;
    info.samples = ov_pcm_total(d, -1);
    require(info.samples > 0, "Empty audio");
    info.seconds = double(info.samples) / info.sampleRate;
    info.bitrateKbps = double(fs::file_size(file)) * 8 / info.seconds / 1000;
    if (auto* value = vorbis_comment_query(ov_comment(d, -1), "QMC_TARGET_KBPS", 0)) {
        try { info.previousTarget = std::stoi(value); } catch (...) {}
    }
    if (decode) {
        std::int64_t samples = 0; long n; int link; float** pcm;
        do {
            if (backgroundCancel) backgroundCheckpoint(*backgroundCancel);
            n = ov_read_float(d, &pcm, 4096, &link);
            if (n > 0) samples += n;
        } while (n > 0);
        require(n == 0 && samples == info.samples, "Decoded sample count mismatch or corrupt audio");
    }
    return info;
}

std::string minify(const std::string& input) {
    require(Json::accept(input), "Invalid JSON");
    std::string result; result.reserve(input.size());
    bool quoted = false, escaped = false;
    // Strip UTF-8 BOM while retaining every numeric/string token verbatim.
    size_t start = input.starts_with("\xef\xbb\xbf") ? 3 : 0;
    for (size_t i = start; i < input.size(); ++i) {
        const char c = input[i];
        if (quoted) {
            result += c;
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') quoted = false;
        } else if (c == '"') { quoted = true; result += c; }
        else if (c != ' ' && c != '\n' && c != '\r' && c != '\t') result += c;
    }
    return result;
}

std::vector<Map> discover(const fs::path& root, std::vector<ScanError>* errors, std::atomic_bool* cancel) {
    require(fs::is_directory(root), "Map directory does not exist");
    std::vector<Map> maps;
    struct CachedMap { Map map; fs::file_time_type directoryStamp,infoStamp;std::uintmax_t infoBytes{};std::string infoFingerprint; };
    static std::mutex indexMutex;
    static std::unordered_map<fs::path,CachedMap> index;
    auto add = [&](const fs::path& directory) {
        auto info = directory / "Info.dat";
        if (!fs::exists(info)) info = directory / "info.dat";
        if (!fs::exists(info)) return;
        const auto directoryStamp=fs::last_write_time(directory),infoStamp=fs::last_write_time(info);
        const auto infoBytes=fs::file_size(info);
        require(infoBytes<=128ULL*1024*1024,"JSON exceeds 128 MiB limit");
        std::atomic_bool running{false};const auto infoFingerprint=audioFingerprint(info,cancel?*cancel:running);
        {
            std::lock_guard lock(indexMutex);const auto found=index.find(directory);
            if(found!=index.end()&&found->second.directoryStamp==directoryStamp&&found->second.infoStamp==infoStamp&&found->second.infoBytes==infoBytes&&found->second.infoFingerprint==infoFingerprint) {
                bool valid=true;
                for(const auto& audio:found->second.map.audio) {
                    std::error_code error;const auto actual=fs::canonical(audio,error);
                    if(error||actual!=audio||!fs::is_regular_file(audio)){valid=false;break;}
                }
                if(valid){maps.push_back(found->second.map);return;}
            }
        }
        Map map; map.directory = directory;
        auto data = Json::parse(read(info));
        map.name = data.value("_songName", data.value("song", Json::object()).value("title", directory.filename().string()));
        std::set<fs::path> audio;
        if (data.contains("_songFilename")) {
            map.songAudio = localFile(directory, data.at("_songFilename").get<std::string>());
            audio.insert(map.songAudio);
        }
        if (data.contains("audio")) {
            for (const auto key : {"songFilename", "previewFilename"})
                if (data["audio"].contains(key) && !data["audio"][key].get<std::string>().empty())
                {
                    auto path = localFile(directory, data["audio"][key].get<std::string>());
                    audio.insert(path);
                    if (std::string_view(key) == "songFilename") map.songAudio = path;
                }
        }
        // A virtual map's song is a marker: there is no audio to recompress or restore.
        std::erase_if(audio, [](const fs::path& path) { return virtualmap::readMarker(path).has_value(); });
        if (!audio.contains(map.songAudio)) map.songAudio.clear();
        map.audio.assign(audio.begin(), audio.end());
        for (const auto& entry : fs::directory_iterator(directory)) {
            if (cancel) backgroundCheckpoint(*cancel);
            const auto ext = entry.path().extension().string();
            if (entry.is_regular_file() && !entry.is_symlink() && entry.path().filename().string().find(".qmc-") == std::string::npos && (ext == ".dat" || ext == ".json")) map.json.push_back(entry.path());
        }
        {std::lock_guard lock(indexMutex);if(index.size()>=16384)index.clear();index.insert_or_assign(directory,CachedMap{map,directoryStamp,infoStamp,infoBytes,infoFingerprint});}
        maps.push_back(std::move(map));
    };
    auto scan = [&](const fs::path& directory) {
        if (cancel && cancel->load()) return;
        if (cancel) backgroundCheckpoint(*cancel);
        if (!errors) { add(directory); return; }
        try { add(directory); }
        catch (const std::exception& e) { errors->push_back({directory, e.what()}); }
    };
    const bool singleMap = fs::exists(root / "Info.dat") || fs::exists(root / "info.dat");
    scan(root);
    if (!singleMap) for (const auto& entry : fs::directory_iterator(root)) {
        if (cancel && cancel->load()) break;
        if (cancel) backgroundCheckpoint(*cancel);
        if (entry.is_directory() && !entry.is_symlink()) scan(entry.path());
    }
    std::sort(maps.begin(), maps.end(), [](auto& a, auto& b) { return a.directory < b.directory; });
    return maps;
}

Json run(const fs::path& root, const Options& options, std::atomic_bool& cancel, Progress progress, const RunHooks& hooks) {
    require(options.bitrateKbps >= 96 && options.bitrateKbps <= 320, "Bitrate must be 96..320 kbps");
    require(options.minimumSaving >= 0 && options.minimumSaving < 1, "Invalid minimum saving");
    require(options.codec == "vorbis" || options.codec == "opus", "Codec must be vorbis or opus");
    const auto start = std::chrono::steady_clock::now();
    const auto freeBefore = fs::space(root).available;
    Json report = {{"target_kbps", options.bitrateKbps}, {"apply", options.apply}, {"minify_json", options.minifyJson},
                   {"codec", options.codec}, {"free_before", freeBefore}, {"files", Json::array()},
                   {"errors",0u},{"converted_audio",0u},{"skipped_files",0u},{"retry_pending",false},{"truncated_rows",0u}};
    const auto append=[&](Json row) {
        if(row["status"]=="error") {
            report["errors"]=report["errors"].get<unsigned>()+1;
            if(!report.contains("first_error"))report["first_error"]=row.value("error",std::string("Unknown error"));
            if(row.value("retryable",false))report["retry_pending"]=true;
        }
        if(row["status"]=="compressed")report["converted_audio"]=report["converted_audio"].get<unsigned>()+1;
        if(row["status"]=="skipped")report["skipped_files"]=report["skipped_files"].get<unsigned>()+1;
        if(report["files"].size()<4096)report["files"].push_back(std::move(row));
        else report["truncated_rows"]=report["truncated_rows"].get<unsigned>()+1;
    };
    if (progress) progress("Reading maps...");
    std::vector<ScanError> scanErrors;
    auto maps = discover(root, &scanErrors, &cancel); report["maps"] = maps.size();
    for (const auto& error : scanErrors)
        append({{"path", error.directory.string()}, {"status", "error"}, {"phase", "scan"}, {"error", error.message}});
    std::int64_t saved = 0, estimated = 0;
    std::size_t index = 0;
    for (const auto& map : maps) {
        if (cancel) break;
        backgroundCheckpoint(cancel);
        if (progress) progress(std::to_string(++index) + "/" + std::to_string(maps.size()) + ": " + map.name);
        if (options.apply) try {
            // Whatever an interrupted run left is made again from the song,
            // which was never touched.
            removeLeftovers(map.directory);
        } catch (const std::exception& e) {
            append({{"map", map.name}, {"path", map.directory.string()}, {"status", "error"}, {"error", e.what()}, {"retryable", true}});
            continue;
        }
        auto files = map.audio;
        if (options.minifyJson) files.insert(files.end(), map.json.begin(), map.json.end());
        for (const auto& path : files) {
            if (cancel) break;
            Json row = {{"map", map.name}, {"path", path.string()}, {"status", "skipped"}};
            bool inspecting=false, cacheFailure=false;
            try {
                backgroundCheckpoint(cancel);
                const bool audio = std::find(map.audio.begin(), map.audio.end(), path) != map.audio.end();
                if (audio && options.apply) {
                    if(auto cached=cachedAudioResult(map.directory,path,options,cancel)) {
                        row.update(*cached);append(std::move(row));continue;
                    }
                }
                auto before = fs::file_size(path); row["before"] = before;
                const auto stamp = fs::last_write_time(path);
                if (audio) {
                    inspecting=true;
                    const auto info = inspect(path, false, &cancel);
                    inspecting=false;
                    row["source_codec"] = info.codec;
                    row["source_kbps"] = info.bitrateKbps; row["samples"] = info.samples;
                    row["sample_rate"] = info.sampleRate; row["channels"] = info.channels;
                    const auto plan = planSong(info, before, options);
                    const auto estimate = plan.estimate;
                    if (plan.action == SongAction::none) row["reason"] = plan.reason;
                    else if (plan.action == SongAction::retarget && options.apply) {
                        // Only the song itself can be fetched again by map hash.
                        if (!hooks.original || path != map.songAudio) row["reason"] = hooks.original ? "extra_audio_kept" : "needs_original";
                        else retargetRow(map.directory, path, options, hooks, cancel, row, saved);
                    }
                    else if (!options.apply) {
                        const auto delta = static_cast<std::int64_t>(before) - static_cast<std::int64_t>(estimate);
                        row["status"] = "estimated"; row["estimated_saving"] = delta; estimated += delta;
                    } else {
                        if (fs::space(path.parent_path()).available <= reserveBytes + estimate + estimate / 4)
                            throw RetryableError(WorkFailure::space, "Not enough free space to compress this song");
                        const auto fingerprint = audioFingerprint(path, cancel);
                        Temporary candidate(path);
                        QMC_CHECKPOINT("created");
                        const Fraction fraction = [&](double value) { if (hooks.stage) hooks.stage(false, value); };
                        if (options.codec == "opus") encodeOpus(path, candidate.path(), options.bitrateKbps, cancel, fraction);
                        else {
                            Decoder decoder(path);
                            VorbisSource source(decoder.value);
                            encodeVorbis(source, candidate.path(), options.bitrateKbps, cancel, fraction);
                        }
                        const auto after = fs::file_size(candidate.path()); row["candidate_bytes"] = after;
                        if (after < before && after <= before * (1 - options.minimumSaving)) {
                            const auto result = inspect(candidate.path(), true, &cancel);
                            requireFaithful(result, info, options);
                            row["output_kbps"] = result.bitrateKbps; row["validated"] = true;
                            row["output_samples"] = result.samples; row["output_sample_rate"] = result.sampleRate;
                            row["output_codec"] = result.codec;
                            require(audioFingerprint(path, cancel) == fingerprint, "Source changed during encoding");
                            // What the original was is on disk before it goes away.
                            recordOriginalAudio(map.directory, path, before, &cancel, fingerprint);
                            QMC_CHECKPOINT("validated");
                            candidate.commit(cancel, [&] {
                                require(fs::file_size(path) == before && fs::last_write_time(path) == stamp, "Source changed during encoding");
                            });
                            QMC_CHECKPOINT("renamed");
                            saved += static_cast<std::int64_t>(before) - static_cast<std::int64_t>(after);
                            row["status"] = "compressed"; row["after"] = after;
                        } else {
                            row["reason"] = "actual_saving_too_low";
                            try{cacheAudioResult(map.directory,path,options,{{"status","skipped"},{"reason","actual_saving_too_low"}},cancel,fingerprint);}
                            catch(const std::exception& e){row["cache_error"]=e.what();}
                        }
                    }
                } else {
                    const auto compact = minify(read(path));
                    if (compact.size() < before) {
                        if (options.apply) {
                            Temporary temp(path);
                            temp.write(compact.data(), compact.size());
                            require(read(temp.path()) == compact, "JSON verification failed");
                            temp.commit(cancel, [&] {
                                require(fs::file_size(path) == before && fs::last_write_time(path) == stamp, "Source changed during minification");
                            });
                            saved += static_cast<std::int64_t>(before - compact.size()); row["status"] = "minified";
                        } else { estimated += static_cast<std::int64_t>(before - compact.size()); row["status"] = "estimated"; }
                        row["after"] = compact.size(); row["hash_changes"] = true;
                    } else row["reason"] = "already_minified";
                }
            } catch (const RetryableError& e) {
                row["status"]=cancel?"cancelled":"error";row["error"]=e.what();row["retryable"]=!cancel.load();
                if(e.reason==WorkFailure::network&&!cancel)report["network_failed"]=true;
                if(e.reason==WorkFailure::space&&!cancel)report["low_disk"]=true;
            } catch (const std::exception& e) {
                row["status"] = cancel ? "cancelled" : "error"; row["error"] = e.what();
                row["retryable"] = isTransient(e) && !cancel;
                cacheFailure = inspecting && !isTransient(e) && dynamic_cast<const std::runtime_error*>(&e);
            }
            if(cacheFailure&&options.apply&&!cancel)try {
                cacheAudioResult(map.directory,path,options,{{"status","error"},{"error",row["error"]},{"retryable",false}},cancel);
            }catch(const std::exception& e){row["cache_error"]=e.what();}
            append(std::move(row));
        }
    }
    report["saved_bytes"] = saved; report["estimated_saving_bytes"] = estimated;
    report["free_after"] = fs::space(root).available; report["cancelled"] = cancel.load();
    report["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return report;
}
}
