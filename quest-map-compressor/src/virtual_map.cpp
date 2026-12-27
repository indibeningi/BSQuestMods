#include "virtual_map.hpp"
#include "map_codec.hpp"
#include "memory_audio.hpp"
#include "restore.hpp"
#include "work_error.hpp"
#include "map_files.hpp"
#include <opusenc.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <stdexcept>
#include <system_error>

namespace qmc::virtualmap {
namespace {
constexpr std::string_view markerTag = "QMC-VIRTUAL-SONG\n";
constexpr std::uint32_t markerSerial = 0x31434d51; // "QMC1"
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

std::string oggPage(std::string_view payload, unsigned char type, std::uint64_t granule, std::uint32_t sequence) {
    require(payload.size() < 255 * 255, "Marker payload too large");
    std::string page = "OggS";
    auto put = [&](std::uint64_t value, int bytes) { for (int i = 0; i < bytes; ++i) page += static_cast<char>(value >> (8 * i)); };
    put(0, 1); put(type, 1); put(granule, 8); put(markerSerial, 4); put(sequence, 4); put(0, 4);
    const auto segments = payload.size() / 255 + 1;
    put(segments, 1);
    for (std::size_t i = 0; i + 1 < segments; ++i) put(255, 1);
    put(payload.size() % 255, 1);
    page += payload;
    std::uint32_t crc = 0;
    for (unsigned char byte : page) {
        crc ^= std::uint32_t(byte) << 24;
        for (int bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ (crc & 0x80000000u ? 0x04c11db7u : 0u);
    }
    for (int i = 0; i < 4; ++i) page[22 + i] = static_cast<char>(crc >> (8 * i));
    return page;
}

std::string readBytes(const fs::path& path, std::uintmax_t limit) {
    const auto size = fs::file_size(path);
    require(size <= limit, "File exceeds size limit");
    std::ifstream in(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    require(bool(in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))), "Cannot read file");
    return bytes;
}

std::string audioKind(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    char head[64]{};
    in.read(head, sizeof(head));
    const std::string_view view(head, static_cast<std::size_t>(in.gcount()));
    if (!view.starts_with("OggS")) return {};
    if (view.find("OpusHead") != std::string_view::npos) return "opus";
    return view.find("vorbis") != std::string_view::npos ? "vorbis" : "";
}

// Throws unless a file of this size fits and still leaves the headset usable.
void requireRoom(const fs::path& directory, std::uintmax_t bytes) {
    if (fs::space(directory).available <= bytes + 16ULL * 1024 * 1024)
        throw RetryableError(WorkFailure::space, "Not enough free space");
}
}

void removePreviews(const fs::path& directory) {
    std::vector<fs::path> previews;
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.is_regular_file() && entry.path().filename().string().starts_with(previewPrefix)) previews.push_back(entry.path());
    for (const auto& preview : previews) fs::remove(preview);
}

std::string previewName(const std::string& hash) { return std::string(previewPrefix) + hash + ".ogg"; }

PreviewWindow previewWindow(double start, double duration, double songSeconds) {
    if (!std::isfinite(start) || start < 0) start = 0;
    if (!std::isfinite(duration) || duration <= 0) duration = 10;
    const auto length = std::min({std::max(duration, 1.0), maximumPreviewSeconds, songSeconds});
    return {std::clamp(start, 0.0, songSeconds - length), length};
}

std::size_t writePreview(const fs::path& directory, const std::string& hash, const SongCache::Bytes& song, std::atomic_bool& cancel) {
    require(hash.size() == 40, "Invalid preview hash");
    const auto info = inspectMemoryAudio(song);
    auto infoPath = directory / "Info.dat";
    if (!fs::exists(infoPath)) infoPath = directory / "info.dat";
    const auto data = nlohmann::json::parse(readBytes(infoPath, 8 * 1024 * 1024));
    auto number = [&](const char* legacy, const char* modern) {
        const nlohmann::json* value = nullptr;
        if (data.contains(legacy)) value = &data.at(legacy);
        else if (data.contains("audio") && data.at("audio").contains(modern)) value = &data.at("audio").at(modern);
        return value && value->is_number() ? value->get<double>() : 0.0;
    };
    const auto window = previewWindow(number("_previewStartTime", "previewStartTime"), number("_previewDuration", "previewDuration"),
                                      double(info.frames) / info.rate);

    std::string output;
    const OpusEncCallbacks callbacks{
        [](void* target, const unsigned char* bytes, opus_int32 size) {
            static_cast<std::string*>(target)->append(reinterpret_cast<const char*>(bytes), static_cast<std::size_t>(size));
            return 0;
        },
        [](void*) { return 0; }};
    const std::unique_ptr<OggOpusComments, decltype(&ope_comments_destroy)> comments(ope_comments_create(), ope_comments_destroy);
    require(bool(comments), "Cannot create preview metadata");
    int error = OPE_OK;
    const std::unique_ptr<OggOpusEnc, decltype(&ope_encoder_destroy)> encoder(
        ope_encoder_create_callbacks(&callbacks, &output, comments.get(), static_cast<opus_int32>(info.rate),
                                     static_cast<int>(info.channels), 0, &error), ope_encoder_destroy);
    require(encoder && error == OPE_OK, "Cannot start the preview encoder");
    // Previews are many and short: medium effort costs little quality.
    require(ope_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(64000)) == OPE_OK &&
            ope_encoder_ctl(encoder.get(), OPUS_SET_COMPLEXITY(5)) == OPE_OK &&
            ope_encoder_ctl(encoder.get(), OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC)) == OPE_OK, "Cannot configure the preview encoder");

    const auto decoder = openMemoryDecoder(song);
    decoder->seek(static_cast<std::uint32_t>(window.start * info.rate));
    auto remaining = static_cast<std::size_t>(window.length * info.rate);
    std::vector<float> block(4096 * info.channels);
    while (remaining) {
        require(!cancel, "Preview cancelled");
        const auto frames = std::min(decoder->read(block), remaining);
        if (!frames) break;
        require(ope_encoder_write_float(encoder.get(), block.data(), static_cast<int>(frames)) == OPE_OK, "Cannot encode the preview");
        remaining -= frames;
    }
    require(ope_encoder_drain(encoder.get()) == OPE_OK && !output.empty(), "Cannot finish the preview");

    removePreviews(directory);
    replaceFileNow(directory / previewName(hash), output.data(), output.size());
    return output.size();
}

std::string makeMarker(const Song& song) {
    require(song.rate > 0 && song.channels >= 1 && song.channels <= 2 && song.samples > 0 && song.mapHash.size() == 40,
            "Invalid virtual song");
    // Vorbis identification header: what SongCore's duration reader checks.
    std::string identification("\x01vorbis\0\0\0\0", 11);
    identification += static_cast<char>(song.channels);
    for (int i = 0; i < 4; ++i) identification += static_cast<char>(song.rate >> (8 * i));
    identification.append(12, '\0');
    identification += static_cast<char>(0xb8);
    identification += '\1';
    const nlohmann::json data{{"map_hash", song.mapHash}, {"rate", song.rate}, {"channels", song.channels},
                              {"samples", song.samples}, {"removed_bytes", song.removedBytes}};
    return oggPage(identification, 2, 0, 0) + oggPage(std::string(markerTag) + data.dump(), 4, song.samples, 1);
}

std::optional<Song> readMarker(const fs::path& file) {
    std::error_code error;
    const auto size = fs::file_size(file, error);
    if (error || size < 64 || size > 4096) return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return std::nullopt;
    const auto at = bytes.find(markerTag);
    if (!bytes.starts_with("OggS") || at == std::string::npos) return std::nullopt;
    try {
        const auto data = nlohmann::json::parse(bytes.substr(at + markerTag.size()));
        Song song{data.at("map_hash").get<std::string>(), data.at("rate").get<std::uint32_t>(),
                  data.at("channels").get<unsigned>(), data.at("samples").get<std::uint64_t>(),
                  data.value("removed_bytes", std::uint64_t{0})};
        // Rebuilding validates every field and rejects a modified marker.
        if (makeMarker(song) != bytes) return std::nullopt;
        return song;
    } catch (const std::exception&) { return std::nullopt; }
}

Change compressData(const fs::path& directory, std::atomic_bool& cancel, int level) {
    Change change;
    for (const auto& path : mapDataFiles(directory)) {
        backgroundCheckpoint(cancel);
        if (codec::isCompressedFile(path)) continue;
        const auto plain = readBytes(path, codec::maximumMapFile);
        const auto packed = codec::compress(plain, level ? level : codec::compressionLevel);
        if (packed.size() >= plain.size()) continue;
        require(codec::decompress(packed) == plain, "Compression verification failed");
        backgroundCheckpoint(cancel);
        requireRoom(directory, packed.size());
        replaceFile(path, packed.data(), packed.size(), cancel);
        ++change.files;
        change.bytes += static_cast<std::int64_t>(plain.size() - packed.size());
    }
    return change;
}

std::vector<fs::path> compressedFiles(const fs::path& directory) {
    std::set<fs::path> files;
    const auto add = [&](const fs::path& path) { if (codec::isCompressedFile(path)) files.insert(path); };
    // Not only what Info.dat names: a map whose Info.dat was damaged or edited
    // must not keep files that only this mod can read.
    for (const auto& entry : fs::directory_iterator(directory))
        if (entry.is_regular_file() && !entry.is_symlink() && entry.path().extension() == ".dat") add(fs::canonical(entry.path()));
    try { for (const auto& path : mapDataFiles(directory)) add(path); } catch (const std::exception&) {}
    return {files.begin(), files.end()};
}

Change expandData(const fs::path& directory, std::atomic_bool& cancel) {
    Change change;
    std::exception_ptr failure;
    for (const auto& path : compressedFiles(directory)) {
        backgroundCheckpoint(cancel);
        try {
            const auto before = fs::file_size(path);
            const auto plain = codec::readMapFile(path);
            requireRoom(directory, plain.size());
            replaceFile(path, plain.data(), plain.size(), cancel);
            ++change.files;
            change.bytes -= static_cast<std::int64_t>(plain.size()) - static_cast<std::int64_t>(before);
        } catch (const RetryableError&) {
            throw;
        } catch (const std::exception&) {
            if (cancel) throw;
            // One damaged file must not keep the others unreadable.
            if (!failure) failure = std::current_exception();
        }
    }
    if (failure) std::rethrow_exception(failure);
    return change;
}

Change removeSong(const fs::path& directory, const std::string& verifiedHash, std::atomic_bool& cancel) {
    const auto audio = songAudioPath(directory);
    if (readMarker(audio)) return {};
    require(mapHash(directory, &cancel) == verifiedHash, "Map differs from the version verified on the server");
    const auto kind = audioKind(audio);
    require(!kind.empty(), "Only Ogg Vorbis or Opus songs can be removed");
    const auto info = inspect(audio, false, &cancel);
    const auto bytes = fs::file_size(audio);
    const Song song{verifiedHash, static_cast<std::uint32_t>(info.sampleRate), static_cast<unsigned>(info.channels),
                    static_cast<std::uint64_t>(info.samples), bytes};
    const auto marker = makeMarker(song);
    if (marker.size() >= bytes) return {};
    // The preview is a convenience: a song it cannot be cut from is still removed.
    std::size_t preview = 0;
    try {
        const auto content = readBytes(audio, 256ULL * 1024 * 1024);
        preview = writePreview(directory, verifiedHash, std::make_shared<const std::vector<std::uint8_t>>(content.begin(), content.end()), cancel);
    } catch (const std::exception&) {
        if (cancel) throw;
    }
    replaceFile(audio, marker.data(), marker.size(), cancel);
    return {1, static_cast<std::int64_t>(bytes) - static_cast<std::int64_t>(marker.size() + preview)};
}
}
