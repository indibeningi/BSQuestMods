#pragma once
#include "pcm_stream.hpp"
#include <filesystem>

namespace qmc {
// Call on the load worker: waits for the initial bounded window, never Unity.
// All subsequent decoder activity is owned by the one shared stream worker.
// Registers a stream on the shared decoder worker and waits until it is primed.
std::shared_ptr<PcmStream> openPooledStream(StreamInfo info, PcmStream::Factory factory, StreamOptions options = {},
                                            const std::function<bool()>& cancelled = {});
std::shared_ptr<PcmStream> openOpusStream(const std::filesystem::path& path,
    StreamOptions options = {}, const std::function<bool()>& cancelled = {});
std::size_t opusStreamResidentBytes() noexcept;
unsigned opusStreamResidentCount() noexcept;
unsigned opusStreamPinnedSources() noexcept;
std::uint64_t opusStreamFailures() noexcept;
void cancelOpusStreams();
}
