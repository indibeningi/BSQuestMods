#pragma once
// Bodies of RTMP audio and video messages (FLV tag format) built from what
// MediaCodec delivers: H.264 and HEVC in Annex-B, AV1 in OBUs and AAC without headers.
// H.264 uses the classic tag; HEVC and AV1, the Enhanced RTMP one.
#include "settings.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace broadcast::flv {

using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;

inline void append(Bytes& out, View data) { out.insert(out.end(), data.begin(), data.end()); }
inline void number(Bytes& out, std::uint32_t value, int bytes) {
    while (bytes-- > 0) out.push_back(static_cast<std::uint8_t>(value >> (8 * bytes)));
}

// Splits on the start codes 00 00 01 and 00 00 00 01.
inline std::vector<View> splitAnnexB(View data) {
    std::vector<View> units;
    std::size_t start = 0;
    bool inside = false;
    const auto close = [&](std::size_t end) {
        while (end > start && data[end - 1] == 0) --end; // Zeros of the next start code.
        if (inside && end > start) units.push_back(data.subspan(start, end - start));
    };
    for (std::size_t i = 0; i + 2 < data.size();) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            close(i);
            i += 3;
            start = i;
            inside = true;
        } else ++i;
    }
    close(data.size());
    return units;
}

// Role of each NAL unit. Parameter sets go in the header, not in the frames.
enum class Nal { Picture, Keyframe, Vps, Sps, Pps, Delimiter };
inline Nal classify(Codec codec, View nal) {
    if (codec == Codec::H264) {
        switch (nal[0] & 0x1F) {
            case 5: return Nal::Keyframe;
            case 7: return Nal::Sps;
            case 8: return Nal::Pps;
            case 9: return Nal::Delimiter;
            default: return Nal::Picture;
        }
    }
    const int type = nal[0] >> 1 & 0x3F;
    if (type >= 16 && type <= 21) return Nal::Keyframe;
    return type == 32 ? Nal::Vps : type == 33 ? Nal::Sps : type == 34 ? Nal::Pps : type == 35 ? Nal::Delimiter : Nal::Picture;
}

namespace detail {

class BitReader {
    View data_;
    std::size_t position_ = 0;

public:
    explicit BitReader(View data) : data_(data) {}
    bool valid() const { return position_ <= data_.size() * 8; }
    void skip(std::size_t count) { position_ += count; }
    std::uint32_t bits(int count) {
        std::uint32_t value = 0;
        for (; count > 0; --count, ++position_)
            value = value << 1 | (position_ / 8 < data_.size() ? data_[position_ / 8] >> (7 - position_ % 8) & 1u : 0u);
        return value;
    }
    std::uint32_t golomb() {
        int zeros = 0;
        while (zeros < 32 && valid() && bits(1) == 0) ++zeros;
        return zeros >= 32 ? 0 : (1u << zeros) - 1 + bits(zeros);
    }
};

// Removes the 03 bytes that prevent false start codes.
inline Bytes unescape(View nal) {
    Bytes out;
    int zeros = 0;
    for (const auto byte : nal) {
        if (zeros >= 2 && byte == 3) { zeros = 0; continue; }
        zeros = byte == 0 ? zeros + 1 : 0;
        out.push_back(byte);
    }
    return out;
}

// HEVCDecoderConfigurationRecord (ISO/IEC 14496-15). Empty if the SPS cannot be parsed.
inline Bytes hevcRecord(View vps, View sps, View pps) {
    const auto raw = unescape(sps);
    if (raw.size() < 15) return {};
    BitReader reader{raw};
    reader.skip(16 + 4); // NAL header and VPS identifier.
    const auto subLayers = reader.bits(3);
    const auto nested = reader.bits(1);
    reader.skip(96); // Profile and level: copied as they are (raw[3..14]).
    if (subLayers > 0) {
        int extra = 0;
        for (std::uint32_t i = 0; i < 8; ++i) {
            const auto profile = reader.bits(1), level = reader.bits(1);
            if (i < subLayers) extra += (profile ? 88 : 0) + (level ? 8 : 0);
        }
        reader.skip(extra);
    }
    reader.golomb(); // SPS identifier.
    const auto chroma = reader.golomb();
    if (chroma == 3) reader.skip(1);
    reader.golomb(); // Width.
    reader.golomb(); // Height.
    if (reader.bits(1)) for (int i = 0; i < 4; ++i) reader.golomb();
    const auto luma = reader.golomb(), chromaDepth = reader.golomb();
    if (!reader.valid() || chroma > 3 || luma > 7 || chromaDepth > 7) return {};

    Bytes out{1};
    append(out, View(raw).subspan(3, 12));
    out.insert(out.end(), {0xF0, 0, 0xFC, static_cast<std::uint8_t>(0xFC | chroma), static_cast<std::uint8_t>(0xF8 | luma),
        static_cast<std::uint8_t>(0xF8 | chromaDepth), 0, 0,
        static_cast<std::uint8_t>((subLayers + 1) << 3 | nested << 2 | 3), 3}); // 4-byte lengths and 3 groups.
    int type = 32;
    for (const auto unit : {vps, sps, pps}) {
        out.push_back(static_cast<std::uint8_t>(0x80 | type++));
        number(out, 1, 2);
        number(out, static_cast<std::uint32_t>(unit.size()), 2);
        append(out, unit);
    }
    return out;
}

// AVCDecoderConfigurationRecord.
inline Bytes avcRecord(View sps, View pps) {
    if (sps.size() < 4) return {};
    Bytes out{1, sps[1], sps[2], sps[3], 0xFF, 0xE1};
    number(out, static_cast<std::uint32_t>(sps.size()), 2);
    append(out, sps);
    out.push_back(1);
    number(out, static_cast<std::uint32_t>(pps.size()), 2);
    append(out, pps);
    return out;
}

// AV1 temporal delimiters do not go inside a container.
inline void appendAv1(Bytes& out, View data) {
    while (!data.empty()) {
        const bool extended = data[0] & 4, sized = data[0] & 2;
        std::size_t position = extended ? 2 : 1, length = 0;
        if (!sized) { append(out, data); return; }
        for (int shift = 0; shift < 35; shift += 7) {
            if (position >= data.size()) return;
            const auto byte = data[position++];
            length |= static_cast<std::size_t>(byte & 0x7F) << shift;
            if (!(byte & 0x80)) break;
        }
        if (length > data.size() - position) return;
        if ((data[0] >> 3 & 15) != 2) append(out, data.first(position + length));
        data = data.subspan(position + length);
    }
}

// Initial byte and Enhanced RTMP FourCC. Packets: 0 header, 1 picture, 3 picture without composition offset.
inline Bytes enhanced(Codec codec, bool keyframe, int packet) {
    Bytes out{static_cast<std::uint8_t>(0x80 | (keyframe ? 1 : 2) << 4 | packet)};
    for (const char c : fourCc(codec)) out.push_back(static_cast<std::uint8_t>(c));
    return out;
}

}

// First message with the codec parameters. `config` is what MediaCodec delivers
// as csd: Annex-B units (H.264, HEVC) or av1C. Empty if it is not valid.
inline Bytes videoHeader(Codec codec, View config) {
    Bytes record;
    if (codec == Codec::Av1) {
        if (config.size() < 4 || config[0] != 0x81) return {};
        record.assign(config.begin(), config.end());
    } else {
        View vps, sps, pps;
        for (const auto nal : splitAnnexB(config)) {
            const auto type = classify(codec, nal);
            if (type == Nal::Vps) vps = nal;
            else if (type == Nal::Sps) sps = nal;
            else if (type == Nal::Pps) pps = nal;
        }
        if (sps.empty() || pps.empty() || std::max({vps.size(), sps.size(), pps.size()}) > 0xFFFF) return {};
        if (codec == Codec::Hevc && vps.empty()) return {};
        record = codec == Codec::Hevc ? detail::hevcRecord(vps, sps, pps) : detail::avcRecord(sps, pps);
    }
    if (record.empty()) return {};
    Bytes out = codec == Codec::H264 ? Bytes{0x17, 0, 0, 0, 0} : detail::enhanced(codec, true, 0);
    append(out, record);
    return out;
}

struct VideoFrame {
    Bytes body; // Empty if there was no picture.
    bool keyframe = false;
};

// No B-frames, so the composition offset is always zero.
// `keyframe` is the encoder's flag; for H.264 and HEVC looking at the data is enough.
inline VideoFrame videoFrame(Codec codec, View data, bool keyframe = false) {
    Bytes picture;
    picture.reserve(data.size() + 16);
    if (codec == Codec::Av1) detail::appendAv1(picture, data);
    else for (const auto nal : splitAnnexB(data)) {
        const auto type = classify(codec, nal);
        if (type != Nal::Picture && type != Nal::Keyframe) continue;
        keyframe = keyframe || type == Nal::Keyframe;
        number(picture, static_cast<std::uint32_t>(nal.size()), 4);
        append(picture, nal);
    }
    if (picture.empty()) return {};
    Bytes body = codec == Codec::H264 ? Bytes{static_cast<std::uint8_t>(keyframe ? 0x17 : 0x27), 1, 0, 0, 0}
        : detail::enhanced(codec, keyframe, codec == Codec::Av1 ? 1 : 3);
    body.reserve(body.size() + picture.size());
    append(body, picture);
    return {std::move(body), keyframe};
}

inline Bytes audioTag(std::uint8_t type, View data) {
    Bytes out{0xAF, type};
    append(out, data);
    return out;
}
inline Bytes audioHeader(View audioSpecificConfig) { return audioTag(0, audioSpecificConfig); }
inline Bytes audioFrame(View aac) { return audioTag(1, aac); }

// FLV file: the same thing that would be sent over the network, so it can be checked with a player.
enum class Tag : std::uint8_t { Audio = 8, Video = 9 };
inline Bytes fileHeader(bool audio) { return {'F', 'L', 'V', 1, static_cast<std::uint8_t>(audio ? 5 : 1), 0, 0, 0, 9, 0, 0, 0, 0}; }
inline Bytes fileTagHeader(Tag tag, std::uint32_t ms, std::size_t size) {
    Bytes out{static_cast<std::uint8_t>(tag)};
    number(out, static_cast<std::uint32_t>(size), 3);
    number(out, ms & 0xFFFFFF, 3);
    number(out, ms >> 24, 1);
    number(out, 0, 3);
    return out;
}
inline Bytes fileTagEnd(std::size_t size) {
    Bytes out;
    number(out, static_cast<std::uint32_t>(size + 11), 4);
    return out;
}

}
