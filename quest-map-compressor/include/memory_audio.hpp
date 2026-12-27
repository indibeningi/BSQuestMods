#pragma once
#include "opus_stream.hpp"
#include "song_cache.hpp"

// Ogg Vorbis (BeatSaver's format) or Ogg Opus held in memory.
namespace qmc {
struct MemoryAudioInfo {
    std::uint32_t frames{};
    unsigned channels{};
    std::uint32_t rate{};
};
MemoryAudioInfo inspectMemoryAudio(const SongCache::Bytes& bytes);
std::unique_ptr<StreamDecoder> openMemoryDecoder(SongCache::Bytes bytes);
// Primed stream on the shared decoder pool; keeps `bytes` alive until retired.
std::shared_ptr<PcmStream> openMemoryStream(SongCache::Bytes bytes, StreamOptions options = {},
                                            const std::function<bool()>& cancelled = {});
// Whole song as bounded interleaved blocks; offset is in interleaved samples.
void decodeMemoryChunks(const SongCache::Bytes& bytes, std::size_t maximumPcmBytes,
                        const std::function<void(std::vector<float>, std::size_t)>& consume,
                        const std::function<bool()>& cancelled = {});
}
