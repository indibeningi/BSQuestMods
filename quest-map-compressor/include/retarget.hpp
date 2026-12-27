#pragma once
#include "compressor.hpp"

namespace qmc {
// Throws unless `result` is `source` re-encoded with these options: same
// length, channels and rate, and marked with the chosen bitrate.
void requireFaithful(const AudioInfo& result, const AudioInfo& source, const Options& options);
AudioInfo inspectMemory(std::span<const std::uint8_t> vorbis);

struct Installed { std::uintmax_t bytes = 0; bool encoded = false; };
// Puts a song made from its downloaded original in place of `audio`, whatever
// is there. The original only ever exists in memory; the disk needs room for
// the result alone. The original itself is stored when compressing it again
// would not make it smaller.
Installed installFromOriginal(const fs::path& directory, const fs::path& audio, std::span<const std::uint8_t> original,
                              const Options& options, const RunHooks& hooks, std::atomic_bool& cancel);
// Fails before anything is downloaded when the result could not be stored.
void requireSpace(const fs::path& directory, std::uintmax_t bytes);

// Applies a new bitrate or codec to a song this mod already compressed, from
// the untouched original given by `hooks.original`. The compressed copy is
// never encoded again: a song whose original is gone stays as it is.
void retargetRow(const fs::path& directory, const fs::path& audio, const Options& options, const RunHooks& hooks,
                 std::atomic_bool& cancel, nlohmann::json& row, std::int64_t& saved);
}
