#pragma once
#include "compressor.hpp"

namespace qmc {
// Decoded audio, one planar block at a time.
struct PcmSource {
    int channels = 0;
    long rate = 0;
    std::int64_t frames = 0;
    virtual ~PcmSource() = default;
    virtual long read(float**& pcm) = 0;  // frames; 0 at the end, throws when corrupt
};
void encodeVorbis(PcmSource& source, const fs::path& output, int kbps, std::atomic_bool& cancel, const Fraction& progress = {});
}
