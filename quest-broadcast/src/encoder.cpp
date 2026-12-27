#include "encoder.hpp"
#include "java_calls.hpp"
#include "log.hpp"
#include <algorithm>
#include <cstring>
#include <memory>

namespace broadcast {
namespace {

using Format = std::unique_ptr<AMediaFormat, decltype(&AMediaFormat_delete)>;

// Constants of android.media.MediaCodecInfo and MediaFormat, which the NDK does not declare.
constexpr int colorFormatSurface = 0x7F000789, modeVbr = 1, modeCbr = 2;
constexpr int bt709 = 1, limitedRange = 2, transferSdr = 3;

HardwareEncoders findHardware() {
    HardwareEncoders out;
    java::Calls java;
    const auto list = java.create("android/media/MediaCodecList", "(I)V", 0);
    const auto infos = static_cast<jobjectArray>(java.call<jobject>(list, "getCodecInfos", "()[Landroid/media/MediaCodecInfo;"));
    for (jsize i = 0, count = java.ok() && infos ? java->GetArrayLength(infos) : 0; i < count && java.ok(); ++i) {
        if (java->PushLocalFrame(32) != 0) break;
        const auto info = java->GetObjectArrayElement(infos, i);
        if (java.call<jboolean>(info, "isEncoder", "()Z") && java.call<jboolean>(info, "isHardwareAccelerated", "()Z")) {
            const auto name = java.text(static_cast<jstring>(java.call<jobject>(info, "getName", "()Ljava/lang/String;")));
            const auto types = static_cast<jobjectArray>(java.call<jobject>(info, "getSupportedTypes", "()[Ljava/lang/String;"));
            for (jsize t = 0; java.ok() && types && t < java->GetArrayLength(types); ++t) {
                const auto type = java.text(static_cast<jstring>(java->GetObjectArrayElement(types, t)));
                for (const auto codec : {Codec::H264, Codec::Hevc, Codec::Av1}) {
                    auto& slot = out.names[static_cast<std::size_t>(codec)];
                    // The ".cq" ones only accept constant quality, which is no good for streaming.
                    // The first one in the list is the one the system prefers. On Quest 2 it is the "OMX." one:
                    // the "c2." one
                    // also shows up and starts, but fails later because it does not accept an input surface.
                    if (slot.empty() && type == mime(codec) && !isSoftwareEncoder(name) && !name.ends_with(".cq")) slot = name;
                }
            }
        }
        java->PopLocalFrame(nullptr);
    }
    out.known = java.ok() && infos;
    LOG_INFO("In hardware: H.264 \"%s\", HEVC \"%s\", AV1 \"%s\"", out.names[0].c_str(), out.names[1].c_str(), out.names[2].c_str());
    return out;
}

}

const HardwareEncoders& hardwareEncoders() { static const auto found = findHardware(); return found; }

bool VideoEncoder::open(Codec type, const VideoSettings& settings, bool everything) {
    const auto& hardware = hardwareEncoders();
    const auto& known = hardware.names[static_cast<std::size_t>(type)];
    codec_ = !hardware.known ? AMediaCodec_createEncoderByType(mime(type)) : known.empty() ? nullptr : AMediaCodec_createCodecByName(known.c_str());
    if (!codec_) { LOG_INFO("%s: the headset has no hardware encoder", broadcast::name(type)); return false; }
    char* name = nullptr;
    if (AMediaCodec_getName(codec_, &name) == AMEDIA_OK && name) { name_ = name; AMediaCodec_releaseName(codec_, name); }
    if (isSoftwareEncoder(name_)) {
        LOG_INFO("%s: there is only a software encoder (%s)", broadcast::name(type), name_.c_str());
        close();
        return false;
    }
    Format format(AMediaFormat_new(), AMediaFormat_delete);
    const auto set = [&](const char* key, int value) { AMediaFormat_setInt32(format.get(), key, value); };
    AMediaFormat_setString(format.get(), AMEDIAFORMAT_KEY_MIME, mime(type));
    set(AMEDIAFORMAT_KEY_WIDTH, settings.width);
    set(AMEDIAFORMAT_KEY_HEIGHT, settings.height);
    set(AMEDIAFORMAT_KEY_COLOR_FORMAT, colorFormatSurface);
    set(AMEDIAFORMAT_KEY_BIT_RATE, settings.bitrateKbps(type) * 1000);
    set(AMEDIAFORMAT_KEY_FRAME_RATE, settings.fps);
    set(AMEDIAFORMAT_KEY_I_FRAME_INTERVAL, settings.keyframeSeconds);
    if (everything) {
        set(AMEDIAFORMAT_KEY_BITRATE_MODE, settings.constantBitrate ? modeCbr : modeVbr);
        set(AMEDIAFORMAT_KEY_PRIORITY, settings.realtime ? 0 : 1);
        set(AMEDIAFORMAT_KEY_OPERATING_RATE, settings.fps);
        set("max-bframes", 0);
        set(AMEDIAFORMAT_KEY_COLOR_STANDARD, bt709);
        set(AMEDIAFORMAT_KEY_COLOR_RANGE, limitedRange);
        set(AMEDIAFORMAT_KEY_COLOR_TRANSFER, transferSdr);
    }
    auto status = AMediaCodec_configure(codec_, format.get(), nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    if (status == AMEDIA_OK) status = AMediaCodec_createInputSurface(codec_, &window_);
    if (status == AMEDIA_OK) status = AMediaCodec_start(codec_);
    if (status != AMEDIA_OK) {
        LOG_ERROR("%s (%s) does not accept %s: %d", broadcast::name(type), name_.c_str(), everything ? "the full configuration" : "not even the minimal one", status);
        close();
        return false;
    }
    type_ = type;
    LOG_INFO("Encoder: %s, %dx%d at %d fps, %d kb/s", name_.c_str(), settings.width, settings.height, settings.fps, settings.bitrateKbps(type));
    return true;
}

bool VideoEncoder::open(const VideoSettings& settings, CodecSet accepted) {
    name_.clear();
    format_.clear();
    for (const auto type : candidates(settings.codec, accepted))
        for (const bool everything : {true, false})
            if (open(type, settings, everything)) return true;
    return false;
}

void VideoEncoder::close() {
    if (codec_) { AMediaCodec_stop(codec_); AMediaCodec_delete(codec_); }
    if (window_) ANativeWindow_release(window_);
    codec_ = nullptr;
    window_ = nullptr;
}

void VideoEncoder::drain(std::int64_t waitUs, const std::function<void(Output&&)>& receive) {
    using Kind = Output::Kind;
    while (true) {
        AMediaCodecBufferInfo info{};
        const auto index = AMediaCodec_dequeueOutputBuffer(codec_, &info, waitUs);
        waitUs = 0;
        if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return;
        if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
        if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            Format format(AMediaCodec_getOutputFormat(codec_), AMediaFormat_delete);
            format_ = AMediaFormat_toString(format.get());
            flv::Bytes config;
            for (const char* key : {"csd-0", "csd-1", "csd-2"}) {
                void* data = nullptr;
                std::size_t size = 0;
                if (AMediaFormat_getBuffer(format.get(), key, &data, &size)) flv::append(config, {static_cast<const std::uint8_t*>(data), size});
            }
            auto header = flv::videoHeader(type_, config);
            if (header.empty()) LOG_ERROR("Invalid %s header (%zu bytes)", broadcast::name(type_), config.size());
            receive({header.empty() ? Kind::Failed : Kind::Header, 0, {std::move(header), true}});
            continue;
        }
        if (index < 0) { LOG_ERROR("MediaCodec failed: %zd", static_cast<ssize_t>(index)); return receive({Kind::Failed, 0, {}}); }
        std::size_t capacity = 0;
        const auto* data = AMediaCodec_getOutputBuffer(codec_, index, &capacity);
        // The parameters have already been read from the output format.
        if (data && info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG)) {
            auto frame = flv::videoFrame(type_, {data + info.offset, static_cast<std::size_t>(info.size)}, info.flags & AMEDIACODEC_BUFFER_FLAG_KEY_FRAME);
            if (!frame.body.empty()) receive({Kind::Frame, info.presentationTimeUs, std::move(frame)});
        }
        AMediaCodec_releaseOutputBuffer(codec_, index, false);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) return receive({Kind::Finished, 0, {}});
    }
}

void VideoEncoder::setBitrate(int kbps) {
    Format change(AMediaFormat_new(), AMediaFormat_delete);
    AMediaFormat_setInt32(change.get(), "video-bitrate", kbps * 1000);
    AMediaCodec_setParameters(codec_, change.get());
}

void VideoEncoder::requestKeyframe() {
    Format change(AMediaFormat_new(), AMediaFormat_delete);
    AMediaFormat_setInt32(change.get(), "request-sync", 0);
    AMediaCodec_setParameters(codec_, change.get());
}

void VideoEncoder::finish() { AMediaCodec_signalEndOfInputStream(codec_); }

bool AudioEncoder::open(int rate, int kbps) {
    rate_ = rate;
    codec_ = AMediaCodec_createEncoderByType("audio/mp4a-latm");
    if (!codec_) { LOG_ERROR("No AAC encoder"); return false; }
    Format format(AMediaFormat_new(), AMediaFormat_delete);
    const auto set = [&](const char* key, int value) { AMediaFormat_setInt32(format.get(), key, value); };
    AMediaFormat_setString(format.get(), AMEDIAFORMAT_KEY_MIME, "audio/mp4a-latm");
    set(AMEDIAFORMAT_KEY_SAMPLE_RATE, rate);
    set(AMEDIAFORMAT_KEY_CHANNEL_COUNT, 2);
    set(AMEDIAFORMAT_KEY_BIT_RATE, kbps * 1000);
    set(AMEDIAFORMAT_KEY_AAC_PROFILE, 2); // AAC-LC.
    auto status = AMediaCodec_configure(codec_, format.get(), nullptr, nullptr, AMEDIACODEC_CONFIGURE_FLAG_ENCODE);
    if (status == AMEDIA_OK) status = AMediaCodec_start(codec_);
    if (status == AMEDIA_OK) return true;
    LOG_ERROR("The AAC encoder does not accept %d Hz: %d", rate, status);
    close();
    return false;
}

bool AudioEncoder::encode(std::span<const std::int16_t> samples, std::int64_t us, const Receive& receive) {
    while (!samples.empty()) {
        const auto input = AMediaCodec_dequeueInputBuffer(codec_, 20'000);
        if (input >= 0) {
            std::size_t capacity = 0;
            auto* data = AMediaCodec_getInputBuffer(codec_, static_cast<std::size_t>(input), &capacity);
            if (!data) return false;
            const auto count = std::min(samples.size(), capacity / sizeof(std::int16_t) & ~std::size_t{1});
            std::memcpy(data, samples.data(), count * sizeof(std::int16_t));
            if (AMediaCodec_queueInputBuffer(codec_, static_cast<std::size_t>(input), 0, count * sizeof(std::int16_t), static_cast<std::uint64_t>(us), 0) != AMEDIA_OK) return false;
            samples = samples.subspan(count);
            us += static_cast<std::int64_t>(count / 2) * 1'000'000 / rate_;
        } else if (input != AMEDIACODEC_INFO_TRY_AGAIN_LATER) return false;
        while (true) {
            AMediaCodecBufferInfo info{};
            const auto output = AMediaCodec_dequeueOutputBuffer(codec_, &info, 0);
            if (output == AMEDIACODEC_INFO_TRY_AGAIN_LATER) break;
            if (output == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
            if (output == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
                Format format(AMediaCodec_getOutputFormat(codec_), AMediaFormat_delete);
                void* config = nullptr;
                std::size_t size = 0;
                if (!AMediaFormat_getBuffer(format.get(), "csd-0", &config, &size)) return false;
                receive(true, 0, flv::audioHeader({static_cast<const std::uint8_t*>(config), size}));
                continue;
            }
            if (output < 0) return false;
            std::size_t capacity = 0;
            const auto* data = AMediaCodec_getOutputBuffer(codec_, static_cast<std::size_t>(output), &capacity);
            if (data && info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG))
                receive(false, info.presentationTimeUs, flv::audioFrame({data + info.offset, static_cast<std::size_t>(info.size)}));
            AMediaCodec_releaseOutputBuffer(codec_, static_cast<std::size_t>(output), false);
        }
    }
    return true;
}

void AudioEncoder::close() {
    if (codec_) { AMediaCodec_stop(codec_); AMediaCodec_delete(codec_); }
    codec_ = nullptr;
}

}
