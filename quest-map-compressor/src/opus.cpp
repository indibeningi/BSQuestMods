#include "compressor.hpp"
#include "storage.hpp"
#include "vorbis_memory.hpp"
#include "map_files.hpp"
#include "pcm_source.hpp"
#include <opusfile.h>
#include <opusenc.h>
#include <vorbis/vorbisfile.h>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <random>
#include <algorithm>
#include <stdexcept>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace qmc {
bool opusPlaybackFits(const AudioInfo& info) {
    if (info.channels < 1 || info.channels > 2 || info.sampleRate <= 0 || info.samples <= 0) return false;
    // Reserve one output frame for rounding of the resampled end position.
    const auto frames = opusPcmLimit / sizeof(float) / info.channels - 1;
    return info.samples <= static_cast<std::int64_t>(frames) * info.sampleRate / 48000;
}
namespace {
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
using OpusFile = std::unique_ptr<OggOpusFile, decltype(&op_free)>;
OpusFile open(const fs::path& path) {
    int error{};
    OpusFile file(op_open_file(path.string().c_str(), &error), op_free);
    check(bool(file), "Cannot open Ogg Opus audio");
    check(op_link_count(file.get()) == 1, "Chained Opus streams unsupported");
    const int channels = op_channel_count(file.get(), -1);
    check(channels >= 1 && channels <= 2, "Only mono/stereo Opus supported");
    return file;
}
}
bool isOpus(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    unsigned char header[27]{}; in.read(reinterpret_cast<char*>(header), 27);
    if (!in || std::memcmp(header, "OggS", 4) || header[4] != 0 || !(header[5] & 2) || header[26] == 0) return false;
    std::array<unsigned char, 255> lacing{};
    in.read(reinterpret_cast<char*>(lacing.data()), header[26]);
    if (!in || lacing[0] < 19) return false;
    char magic[8]{}; in.read(magic, 8);
    return bool(in) && std::memcmp(magic, "OpusHead", 8) == 0;
}
AudioInfo inspectOpus(const fs::path& path, bool decode, std::atomic_bool* backgroundCancel) {
    if (backgroundCancel) backgroundCheckpoint(*backgroundCancel);
    auto file = open(path);
    AudioInfo info; info.codec = "opus"; info.sampleRate = 48000;
    info.channels = op_channel_count(file.get(), -1);
    info.samples = op_pcm_total(file.get(), -1);
    check(info.samples > 0, "Empty Opus audio");
    info.seconds = double(info.samples) / 48000;
    info.bitrateKbps = double(fs::file_size(path)) * 8 / info.seconds / 1000;
    auto* tags = op_tags(file.get(), -1);
    if (auto* value = opus_tags_query(tags, "QMC_TARGET_KBPS", 0)) {
        try { info.previousTarget = std::stoi(value); } catch (...) {}
    }
    if (decode) {
        float pcm[8192]; int count{}; std::int64_t samples{};
        do {
            if (backgroundCancel) backgroundCheckpoint(*backgroundCancel);
            count = op_read_float(file.get(), pcm, 8192, nullptr);
            if (count > 0) samples += count;
        } while (count > 0);
        check(count == 0 && samples == info.samples, "Corrupt Opus audio or sample count mismatch");
    }
    return info;
}
std::vector<float> decodeOpus(const fs::path& path, std::size_t maximumBytes, const std::function<bool()>& cancelled) {
    auto file = open(path);
    const auto samples = op_pcm_total(file.get(), -1);
    const auto channels = op_channel_count(file.get(), -1);
    check(samples > 0 && std::uint64_t(samples) <= maximumBytes / sizeof(float) / channels, "Opus exceeds PCM memory limit");
    std::vector<float> pcm(std::size_t(samples) * channels);
    std::size_t offset = 0;
    while (offset < pcm.size()) {
        check(!cancelled || !cancelled(), "Opus load cancelled");
        const int count = op_read_float(file.get(), pcm.data() + offset,
                                       static_cast<int>(std::min<std::size_t>(8192, pcm.size() - offset)), nullptr);
        check(count > 0, "Corrupt or truncated Opus audio");
        offset += std::size_t(count) * channels;
    }
    float tail[8192]; check(op_read_float(file.get(), tail, 8192, nullptr) == 0, "Opus duration mismatch");
    return pcm;
}
namespace {
void writeOpus(OggVorbis_File& source, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress) {
    check(ov_streams(&source) == 1, "Chained Vorbis input unsupported");
    auto* info = ov_info(&source, -1);
    check(info && info->channels >= 1 && info->channels <= 2, "Only mono/stereo supported");
    const auto total = ov_pcm_total(&source, -1);
    std::int64_t done = 0;
    std::unique_ptr<OggOpusComments, decltype(&ope_comments_destroy)> comments(ope_comments_create(), ope_comments_destroy);
    check(bool(comments), "Cannot allocate Opus comments");
    check(ope_comments_add(comments.get(), "QMC_TARGET_KBPS", std::to_string(kbps).c_str()) == OPE_OK, "Cannot set Opus metadata");
    int error{};
    // The library's own file writer hides errors that only show when closing.
    struct Target { OutputFile file; std::exception_ptr failure; } target{OutputFile(output), {}};
    const OpusEncCallbacks callbacks{
        [](void* opaque, const unsigned char* bytes, opus_int32 size) {
            auto& out = *static_cast<Target*>(opaque);
            try { out.file.write(bytes, static_cast<std::size_t>(size)); return 0; }
            catch (...) { out.failure = std::current_exception(); return 1; }
        },
        [](void*) { return 0; }};
    const auto written = [&](int result, const char* message) {
        if (target.failure) std::rethrow_exception(target.failure);
        check(result == OPE_OK, message);
    };
    std::unique_ptr<OggOpusEnc, decltype(&ope_encoder_destroy)> enc(
        ope_encoder_create_callbacks(&callbacks, &target, comments.get(), info->rate, info->channels, 0, &error), ope_encoder_destroy);
    check(bool(enc), "Cannot create Opus encoder");
    check(ope_encoder_ctl(enc.get(), OPUS_SET_BITRATE(kbps * 1000)) == OPE_OK, "Cannot set Opus bitrate");
    check(ope_encoder_ctl(enc.get(), OPUS_SET_COMPLEXITY(10)) == OPE_OK, "Cannot set Opus effort");
    check(ope_encoder_ctl(enc.get(), OPUS_SET_VBR(1)) == OPE_OK, "Cannot set Opus VBR");
    check(ope_encoder_ctl(enc.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC)) == OPE_OK, "Cannot set music mode");
    std::vector<float> interleaved(4096 * info->channels);
    while (true) {
        backgroundCheckpoint(cancel);
        float** pcm{}; int link{};
        const long count = ov_read_float(&source, &pcm, 4096, &link);
        check(count >= 0, "Corrupt Vorbis input");
        if (!count) break;
        for (long i = 0; i < count; ++i) for (int c = 0; c < info->channels; ++c)
            interleaved[i * info->channels + c] = pcm[c][i];
        written(ope_encoder_write_float(enc.get(), interleaved.data(), count), "Opus encoding failed");
        done += count;
        if (progress && total > 0) progress(double(done) / double(total));
        QMC_CHECKPOINT("encoding");
    }
    backgroundCheckpoint(cancel);
    written(ope_encoder_drain(enc.get()), "Opus finalization failed");
    enc.reset();
    target.file.finish();
}
struct OpusSource : PcmSource {
    OpusFile file;
    std::vector<float> interleaved, planar;
    float* planes[2]{};
    explicit OpusSource(const fs::path& path) : file(open(path)), interleaved(8192), planar(8192) {
        channels = op_channel_count(file.get(), -1);
        rate = 48000;
        frames = op_pcm_total(file.get(), -1);
    }
    long read(float**& pcm) override {
        const int count = op_read_float(file.get(), interleaved.data(), static_cast<int>(interleaved.size()), nullptr);
        check(count >= 0, "Corrupt Opus audio");
        for (int c = 0; c < channels; ++c) {
            planes[c] = planar.data() + planar.size() / 2 * static_cast<std::size_t>(c);
            for (int i = 0; i < count; ++i) planes[c][i] = interleaved[static_cast<std::size_t>(i * channels + c)];
        }
        pcm = planes;
        return count;
    }
};
}
void opusToVorbis(const fs::path& input, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress) {
    backgroundCheckpoint(cancel);
    OpusSource source(input);
    encodeVorbis(source, output, kbps, cancel, progress);
}
void encodeOpus(const fs::path& input, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress) {
    backgroundCheckpoint(cancel);
    OggVorbis_File source{};
    check(ov_fopen(input.string().c_str(), &source) == 0, "Cannot open Vorbis input");
    struct Guard { OggVorbis_File* p; ~Guard() { ov_clear(p); } } guard{&source};
    writeOpus(source, output, kbps, cancel, progress);
}
void encodeOpus(std::span<const std::uint8_t> vorbis, const fs::path& output, int kbps, std::atomic_bool& cancel,
                const Fraction& progress) {
    backgroundCheckpoint(cancel);
    MemoryVorbis source(vorbis);
    writeOpus(source.file, output, kbps, cancel, progress);
}
void decodeOpusChunks(const fs::path& path,std::size_t maximumBytes,
    const std::function<void(std::vector<float>,std::size_t)>& consume,const std::function<bool()>& cancelled) {
    auto file=open(path);const auto samples=op_pcm_total(file.get(),-1);const auto channels=op_channel_count(file.get(),-1);
    check(samples>0&&std::uint64_t(samples)<=maximumBytes/sizeof(float)/channels,"Opus exceeds PCM memory limit");
    const auto total=std::size_t(samples)*channels;std::size_t offset=0;
    while(offset<total) {
        check(!cancelled||!cancelled(),"Opus load cancelled");
        std::vector<float> block(std::min<std::size_t>(65536*channels,total-offset));std::size_t filled=0;
        while(filled<block.size()) {
            check(!cancelled||!cancelled(),"Opus load cancelled");
            const auto count=op_read_float(file.get(),block.data()+filled,static_cast<int>(std::min<std::size_t>(8192,block.size()-filled)),nullptr);
            check(count>0,"Corrupt or truncated Opus audio");filled+=std::size_t(count)*channels;
        }
        consume(std::move(block),offset);offset+=filled;
    }
    float tail[8192];check(op_read_float(file.get(),tail,8192,nullptr)==0,"Opus duration mismatch");
}
OpusTestSample prepareOpusTest(const fs::path& mapsRoot, const fs::path& output,
                              int bitrate, std::atomic_bool& cancel, Progress progress) {
    check(bitrate >= 96 && bitrate <= 320, "Test bitrate must be 96..320 kbps");
    const auto root = fs::canonical(mapsRoot);
    const auto destination = fs::weakly_canonical(output);
    const auto relative = destination.lexically_relative(root);
    check(!relative.empty() && *relative.begin() == "..", "Test output must be outside the original map library");
    std::mt19937 random(std::random_device{}());
    std::vector<fs::path> candidates;
    if (fs::exists(root / "Info.dat") || fs::exists(root / "info.dat")) candidates.push_back(root);
    else {
        // Reservoir sampling reads only a bounded number of Info files, even in
        // libraries with tens of thousands of maps.
        std::size_t seen = 0;
        for (const auto& entry : fs::directory_iterator(root)) {
            check(!cancel, "Opus test cancelled");
            if (!entry.is_directory() || entry.is_symlink()) continue;
            ++seen;
            if (candidates.size() < 64) candidates.push_back(entry.path());
            else if (auto index = std::uniform_int_distribution<std::size_t>(0, seen - 1)(random); index < 64)
                candidates[index] = entry.path();
        }
    }
    std::shuffle(candidates.begin(), candidates.end(), random);
    for (const auto& directory : candidates) {
        check(!cancel, "Opus test cancelled");
        OpusTestSample sample;
        try {
            const auto maps = discover(directory);
            if (maps.empty() || maps.front().songAudio.empty()) continue;
            sample.source = maps.front().songAudio;
            sample.originalInfo = inspect(sample.source);
            if (sample.originalInfo.codec != "vorbis" || !opusPlaybackFits(sample.originalInfo)) continue;
            sample.name = maps.front().name;
        } catch (...) { continue; }
        sample.output = destination; sample.originalBytes = fs::file_size(sample.source);
        const auto sourceStamp = fs::last_write_time(sample.source);
        if (progress) progress("Recodificando copia: " + sample.name);
        fs::create_directories(destination.parent_path());
        check(fs::space(destination.parent_path()).available > 64ULL * 1024 * 1024 + sample.originalBytes, "Insufficient free space for Opus test");
        const fs::path temporary = destination.string() + ".partial";
        struct Cleanup { fs::path path; ~Cleanup() { std::error_code e; fs::remove(path, e); } } cleanup{temporary};
        encodeOpus(sample.source, temporary, bitrate, cancel);
        sample.opusInfo = inspectOpus(temporary, true);
        const auto expected = (sample.originalInfo.samples * 48000 + sample.originalInfo.sampleRate / 2) / sample.originalInfo.sampleRate;
        check(std::abs(sample.opusInfo.samples - expected) <= 1 && sample.opusInfo.channels == sample.originalInfo.channels, "Opus test timing validation failed");
        check(!cancel, "Opus test cancelled");
        check(fs::file_size(sample.source) == sample.originalBytes && fs::last_write_time(sample.source) == sourceStamp, "Original changed during test");
        sample.opusBytes = fs::file_size(temporary);
#ifdef _WIN32
        // This path is explicitly outside the original library and belongs to the test cache.
        fs::remove(destination);
#endif
        fs::rename(temporary, destination);
        return sample;
    }
    throw std::runtime_error("No suitable Vorbis song found in the random sample; try again");
}
}
