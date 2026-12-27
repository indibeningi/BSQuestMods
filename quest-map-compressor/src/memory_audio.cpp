#include "memory_audio.hpp"
#include <vorbis/vorbisfile.h>
#include <opusfile.h>
#include <algorithm>
#include <climits>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace qmc {
namespace {
struct Cursor {
    SongCache::Bytes bytes;
    std::size_t position = 0;
    static std::size_t read(void* out, std::size_t size, std::size_t count, void* self) {
        auto& c = *static_cast<Cursor*>(self);
        if (!size) return 0;
        const auto n = std::min(count, (c.bytes->size() - c.position) / size);
        std::memcpy(out, c.bytes->data() + c.position, n * size);
        c.position += n * size;
        return n;
    }
    static int seek(void* self, ogg_int64_t offset, int whence) {
        auto& c = *static_cast<Cursor*>(self);
        const auto base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? static_cast<ogg_int64_t>(c.position)
                                                                      : static_cast<ogg_int64_t>(c.bytes->size());
        const auto target = base + offset;
        if (target < 0 || target > static_cast<ogg_int64_t>(c.bytes->size())) return -1;
        c.position = static_cast<std::size_t>(target);
        return 0;
    }
    static long tell(void* self) { return static_cast<long>(static_cast<Cursor*>(self)->position); }
};

struct Decoder : StreamDecoder {
    virtual std::uint32_t rate() const = 0;
};

class VorbisDecoder final : public Decoder {
    Cursor cursor;
    OggVorbis_File file{};
    StreamInfo format;
    std::uint32_t sampleRate{};
public:
    explicit VorbisDecoder(SongCache::Bytes bytes) : cursor{std::move(bytes)} {
        const ov_callbacks callbacks{Cursor::read, Cursor::seek, nullptr, Cursor::tell};
        if (ov_open_callbacks(&cursor, &file, nullptr, 0, callbacks) != 0)
            throw std::runtime_error("Cannot open downloaded Vorbis audio");
        const auto* info = ov_info(&file, -1);
        const auto frames = ov_pcm_total(&file, -1);
        if (ov_streams(&file) != 1 || !info || info->channels < 1 || info->channels > 2 || info->rate <= 0 ||
            frames <= 0 || frames > INT_MAX) {
            ov_clear(&file);
            throw std::runtime_error("Unsupported Vorbis geometry");
        }
        format = {std::uint32_t(frames), unsigned(info->channels)};
        sampleRate = static_cast<std::uint32_t>(info->rate);
    }
    ~VorbisDecoder() override { ov_clear(&file); }
    StreamInfo info() const override { return format; }
    std::uint32_t rate() const override { return sampleRate; }
    void seek(std::uint32_t frame) override {
        if (ov_pcm_seek(&file, frame) != 0) throw std::runtime_error("Vorbis seek failed");
    }
    std::size_t read(std::span<float> output) override {
        float** planes = nullptr;
        int link = 0;
        const auto wanted = static_cast<int>(std::min<std::size_t>(output.size() / format.channels, 4096));
        long n;
        do n = ov_read_float(&file, &planes, wanted, &link);
        while (n == OV_HOLE);
        if (n < 0) throw std::runtime_error("Corrupt Vorbis audio");
        for (long frame = 0; frame < n; ++frame)
            for (unsigned channel = 0; channel < format.channels; ++channel)
                output[static_cast<std::size_t>(frame) * format.channels + channel] = planes[channel][frame];
        return static_cast<std::size_t>(n);
    }
};

class OpusMemoryDecoder final : public Decoder {
    SongCache::Bytes bytes;
    std::unique_ptr<OggOpusFile, decltype(&op_free)> file{nullptr, op_free};
    StreamInfo format;
public:
    explicit OpusMemoryDecoder(SongCache::Bytes data) : bytes(std::move(data)) {
        int error = 0;
        file.reset(op_open_memory(bytes->data(), bytes->size(), &error));
        if (!file) throw std::runtime_error("Cannot open downloaded Opus audio");
        const auto channels = op_channel_count(file.get(), -1);
        const auto frames = op_pcm_total(file.get(), -1);
        if (op_link_count(file.get()) != 1 || channels < 1 || channels > 2 || frames <= 0 || frames > INT_MAX)
            throw std::runtime_error("Unsupported Opus geometry");
        format = {std::uint32_t(frames), unsigned(channels)};
    }
    StreamInfo info() const override { return format; }
    std::uint32_t rate() const override { return 48000; }
    void seek(std::uint32_t frame) override {
        if (op_pcm_seek(file.get(), frame) != 0) throw std::runtime_error("Opus seek failed");
    }
    std::size_t read(std::span<float> output) override {
        const auto n = op_read_float(file.get(), output.data(), static_cast<int>(output.size()), nullptr);
        if (n < 0) throw std::runtime_error("Corrupt Opus audio");
        return static_cast<std::size_t>(n);
    }
};

std::unique_ptr<Decoder> open(SongCache::Bytes bytes) {
    if (!bytes || bytes->size() < 64 || std::memcmp(bytes->data(), "OggS", 4) != 0)
        throw std::runtime_error("Downloaded song is not Ogg audio");
    const std::string_view head(reinterpret_cast<const char*>(bytes->data()), 64);
    if (head.find("OpusHead") != std::string_view::npos) return std::make_unique<OpusMemoryDecoder>(std::move(bytes));
    return std::make_unique<VorbisDecoder>(std::move(bytes));
}
}

std::unique_ptr<StreamDecoder> openMemoryDecoder(SongCache::Bytes bytes) { return open(std::move(bytes)); }

MemoryAudioInfo inspectMemoryAudio(const SongCache::Bytes& bytes) {
    const auto decoder = open(bytes);
    return {decoder->info().frames, decoder->info().channels, decoder->rate()};
}

std::shared_ptr<PcmStream> openMemoryStream(SongCache::Bytes bytes, StreamOptions options,
                                            const std::function<bool()>& cancelled) {
    const auto info = open(bytes)->info();
    return openPooledStream(info, [bytes = std::move(bytes)] { return openMemoryDecoder(bytes); }, options, cancelled);
}

void decodeMemoryChunks(const SongCache::Bytes& bytes, std::size_t maximumPcmBytes,
                        const std::function<void(std::vector<float>, std::size_t)>& consume,
                        const std::function<bool()>& cancelled) {
    const auto decoder = open(bytes);
    const auto info = decoder->info();
    if (std::uint64_t(info.frames) * info.channels * sizeof(float) > maximumPcmBytes)
        throw std::runtime_error("Song exceeds playback memory limit");
    constexpr std::size_t blockFrames = 65536;
    std::uint32_t done = 0;
    while (done < info.frames) {
        std::vector<float> block(std::min<std::size_t>(blockFrames, info.frames - done) * info.channels);
        std::size_t filled = 0;
        while (filled < block.size()) {
            if (cancelled && cancelled()) throw std::runtime_error("Song load cancelled");
            const auto n = decoder->read(std::span(block).subspan(filled));
            if (!n) throw std::runtime_error("Truncated downloaded audio");
            filled += n * info.channels;
        }
        const auto offset = std::size_t(done) * info.channels;
        done += static_cast<std::uint32_t>(block.size() / info.channels);
        consume(std::move(block), offset);
    }
}
}
