#include "retarget.hpp"
#include "map_files.hpp"
#include "restore.hpp"
#include "vorbis_memory.hpp"
#include "work_error.hpp"
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <system_error>

namespace qmc {
namespace {
constexpr std::uintmax_t reserveBytes = 16 * 1024 * 1024;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
std::uintmax_t roomFor(double seconds, const Options& options) {
    return static_cast<std::uintmax_t>(seconds * options.bitrateKbps * 1000 / 8 * 1.25);
}
}

void requireSpace(const fs::path& directory, std::uintmax_t bytes) {
    if (fs::space(directory).available <= reserveBytes + bytes)
        throw RetryableError(WorkFailure::space, "Not enough free space for this song");
}

void requireFaithful(const AudioInfo& result, const AudioInfo& source, const Options& options) {
    const bool opus = options.codec == "opus";
    const auto expected = opus ? (source.samples * 48000 + source.sampleRate / 2) / source.sampleRate : source.samples;
    require(result.codec == options.codec && result.previousTarget == options.bitrateKbps && result.channels == source.channels &&
            result.sampleRate == (opus ? 48000 : source.sampleRate) && std::llabs(result.samples - expected) <= (opus ? 1 : 0),
            "Re-encoded audio failed verification");
}

AudioInfo inspectMemory(std::span<const std::uint8_t> bytes) {
    MemoryVorbis source(bytes);
    require(ov_streams(&source.file) == 1, "Chained Ogg streams are unsupported");
    auto* vorbis = ov_info(&source.file, -1);
    require(vorbis && vorbis->rate > 0 && vorbis->channels > 0, "Invalid audio format");
    AudioInfo info;
    info.channels = vorbis->channels;
    info.sampleRate = vorbis->rate;
    info.samples = ov_pcm_total(&source.file, -1);
    require(info.samples > 0, "Empty audio");
    info.seconds = double(info.samples) / info.sampleRate;
    info.bitrateKbps = double(bytes.size()) * 8 / info.seconds / 1000;
    if (auto* value = vorbis_comment_query(ov_comment(&source.file, -1), "QMC_TARGET_KBPS", 0))
        info.previousTarget = std::atoi(value);
    return info;
}

Installed installFromOriginal(const fs::path& directory, const fs::path& audio, std::span<const std::uint8_t> original,
                              const Options& options, const RunHooks& hooks, std::atomic_bool& cancel) {
    const auto before = fs::file_size(audio);
    const auto stamp = fs::last_write_time(audio);
    const auto name = fs::canonical(audio).lexically_relative(fs::canonical(directory)).generic_string();
    const auto info = inspectMemory(original);
    Installed result{0, planSong(info, original.size(), options).action == SongAction::encode};
    requireSpace(directory, result.encoded ? roomFor(info.seconds, options) : original.size());
    Temporary candidate(audio);
    if (result.encoded) {
        const Fraction fraction = [&](double value) { if (hooks.stage) hooks.stage(false, value); };
        if (options.codec == "opus") encodeOpus(original, candidate.path(), options.bitrateKbps, cancel, fraction);
        else encodeVorbis(original, candidate.path(), options.bitrateKbps, cancel, fraction);
        requireFaithful(inspect(candidate.path(), true, &cancel), info, options);
        result.encoded = fs::file_size(candidate.path()) < original.size();
    }
    if (result.encoded) recordOriginalAudio(directory, name, info, original, &cancel);
    else {
        requireSpace(directory, original.size());
        candidate.write(original.data(), original.size());
    }
    result.bytes = fs::file_size(candidate.path());
    backgroundCheckpoint(cancel);
    QMC_CHECKPOINT("map_retarget");
    candidate.commit(cancel, [&] {
        require(fs::file_size(audio) == before && fs::last_write_time(audio) == stamp, "Song changed while it was being prepared");
    });
    QMC_CHECKPOINT("map_retargeted");
    if (!result.encoded) forgetOriginalAudio(directory, name);
    return result;
}

void retargetRow(const fs::path& directory, const fs::path& audio, const Options& options, const RunHooks& hooks,
                 std::atomic_bool& cancel, nlohmann::json& row, std::int64_t& saved) {
    const auto before = fs::file_size(audio);
    const auto current = inspect(audio, false, &cancel);
    const auto name = fs::canonical(audio).lexically_relative(fs::canonical(directory)).generic_string();
    requireSpace(directory, roomFor(current.seconds, options));
    std::vector<std::uint8_t> original;
    try {
        const auto record = originalRecord(directory, name, &cancel);
        if (hooks.stage) hooks.stage(true, 0);
        original = hooks.original(directory, cancel);
        if (!record.is_null() && record.contains("original_sha256"))
            require(bytesFingerprint(original) == record.at("original_sha256").get<std::string>(),
                    "Downloaded song differs from the one compressed before");
        const auto info = inspectMemory(original);
        require(info.previousTarget == 0 && info.channels == current.channels && std::abs(info.seconds - current.seconds) <= 0.05,
                "Downloaded song does not match the installed one");
    } catch (const RetryableError&) {
        throw;
    } catch (const std::system_error&) {
        throw;
    } catch (const std::exception& error) {
        if (cancel) throw;
        // Removed from BeatSaver, edited, or never published: the copy on the
        // headset is the best one left, so it is not touched.
        row["status"] = "kept";
        row["reason"] = "original_unavailable";
        row["error"] = error.what();
        return;
    }
    const auto installed = installFromOriginal(directory, audio, original, options, hooks, cancel);
    saved += static_cast<std::int64_t>(before) - static_cast<std::int64_t>(installed.bytes);
    row["status"] = "compressed";
    row["validated"] = true;
    row["after"] = installed.bytes;
    row["reason"] = installed.encoded ? "retargeted" : "original_restored";
}
}
