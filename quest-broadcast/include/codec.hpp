#pragma once
// Which codec is used: the most modern one supported by both the headset (in hardware) and the destination.
#include <cstdint>
#include <string_view>
#include <vector>

namespace broadcast {

enum class Codec : std::uint8_t { H264, Hevc, Av1 }; // From oldest to newest.
enum class CodecChoice : std::uint8_t { Auto, H264, Hevc, Av1 };

// What the destination accepts. Every RTMP server accepts H.264.
struct CodecSet {
    bool hevc = false, av1 = false;
    constexpr bool has(Codec codec) const { return codec == Codec::H264 || (codec == Codec::Hevc ? hevc : av1); }
};

constexpr const char* name(Codec codec) { return codec == Codec::Av1 ? "AV1" : codec == Codec::Hevc ? "HEVC" : "H.264"; }
constexpr const char* mime(Codec codec) { return codec == Codec::Av1 ? "video/av01" : codec == Codec::Hevc ? "video/hevc" : "video/avc"; }
// Enhanced RTMP identifier. H.264 uses the classic tag.
constexpr std::string_view fourCc(Codec codec) { return codec == Codec::Av1 ? "av01" : codec == Codec::Hevc ? "hvc1" : "avc1"; }

// Codecs in the order to try them on the headset. A manually chosen codec that cannot
// be used falls back to the next older one; it never moves up to a newer one.
inline std::vector<Codec> candidates(CodecChoice choice, CodecSet accepted) {
    std::vector<Codec> result;
    for (const auto codec : {Codec::Av1, Codec::Hevc, Codec::H264}) {
        const bool allowed = choice == CodecChoice::Auto || static_cast<int>(codec) < static_cast<int>(choice);
        if (allowed && accepted.has(codec)) result.push_back(codec);
    }
    return result;
}

// Encoding in software would take CPU away from the game. These are the names Android itself uses.
constexpr bool isSoftwareEncoder(std::string_view encoder) {
    return encoder.empty() || encoder.starts_with("c2.android.") || encoder.starts_with("OMX.google.") ||
        encoder.find(".sw.") != std::string_view::npos;
}

// YouTube does not announce codecs on connect, but documents all three for RTMP(S).
constexpr CodecSet knownCodecs(std::string_view host) {
    const bool youtube = host.ends_with(".rtmp.youtube.com") || host.ends_with(".rtmps.youtube.com");
    return {youtube, youtube};
}

}
