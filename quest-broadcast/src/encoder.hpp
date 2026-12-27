#pragma once
// MediaCodec encoders: hardware video with an input surface and AAC sound.
#include "flv.hpp"
#include "settings.hpp"
#include <android/native_window.h>
#include <array>
#include <cstdint>
#include <functional>
#include <media/NdkMediaCodec.h>
#include <span>
#include <string>

namespace broadcast {

// Hardware encoder of each codec, in Codec order; empty if the headset has none.
// `known` false: Android did not answer, and it will only be known when opening it.
struct HardwareEncoders { std::array<std::string, 3> names; bool known = false; };
const HardwareEncoders& hardwareEncoders(); // The first time takes a while: better on another thread.

class VideoEncoder {
    AMediaCodec* codec_ = nullptr;
    ANativeWindow* window_ = nullptr;
    Codec type_ = Codec::H264;
    std::string name_, format_;

    bool open(Codec type, const VideoSettings& settings, bool everything);

public:
    struct Output {
        enum class Kind { Header, Frame, Failed, Finished };
        Kind kind;
        std::int64_t us = 0;
        flv::VideoFrame frame; // Body already packed for RTMP/FLV.
    };

    VideoEncoder() = default;
    VideoEncoder(const VideoEncoder&) = delete;
    ~VideoEncoder() { close(); }

    // Tries codecs from the most modern to the oldest. It never uses a software one.
    bool open(const VideoSettings& settings, CodecSet accepted);
    // Delivers whatever is ready. Waits at most `waitUs` for the first one.
    void drain(std::int64_t waitUs, const std::function<void(Output&&)>& receive);
    void setBitrate(int kbps);
    void requestKeyframe();
    void finish();
    void close();

    ANativeWindow* window() const { return window_; }
    Codec type() const { return type_; }
    const std::string& name() const { return name_; }
    const std::string& format() const { return format_; } // What the encoder actually accepted.
};

// Stereo AAC-LC. Everything is called from the same thread.
class AudioEncoder {
    AMediaCodec* codec_ = nullptr;
    int rate_ = 0;

public:
    // `body`: FLV tag body. The header arrives once, before the first block.
    using Receive = std::function<void(bool header, std::int64_t us, flv::Bytes&& body)>;

    AudioEncoder() = default;
    AudioEncoder(const AudioEncoder&) = delete;
    ~AudioEncoder() { close(); }
    bool open(int rate, int kbps);
    // `samples`: left and right interleaved. false: the encoder failed.
    bool encode(std::span<const std::int16_t> samples, std::int64_t us, const Receive& receive);
    void close();
};

}
