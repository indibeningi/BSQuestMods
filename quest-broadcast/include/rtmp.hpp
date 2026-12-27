#pragma once
// RTMP publishing, with Enhanced RTMP for HEVC and AV1. It opens no connections: it receives
// the server's bytes and leaves ready the ones to send back, so the same
// code serves TCP, TLS and the PC tests.
#include "amf.hpp"
#include "settings.hpp"
#include <array>
#include <charconv>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace broadcast::rtmp {

using amf::Value;
using flv::Bytes;
using flv::View;

struct Target {
    bool tls = false;
    std::string host, app, key;
    int port = 1935;
    std::string url() const { return std::string(tls ? "rtmps://" : "rtmp://") + host + ":" + std::to_string(port) + "/" + app; }
};

// `url` has already passed rtmpProblem().
inline std::optional<Target> parseTarget(std::string_view url, std::string_view key) {
    Target target;
    target.tls = url.starts_with("rtmps://");
    target.port = target.tls ? 443 : 1935;
    if (!target.tls && !url.starts_with("rtmp://")) return std::nullopt;
    url.remove_prefix(target.tls ? 8 : 7);
    const auto slash = url.find('/');
    if (slash == std::string_view::npos) return std::nullopt;
    auto address = url.substr(0, slash), app = url.substr(slash + 1);
    while (app.ends_with('/')) app.remove_suffix(1);
    if (const auto colon = address.rfind(':'); colon != std::string_view::npos) {
        const auto port = address.substr(colon + 1);
        const auto parsed = std::from_chars(port.data(), port.data() + port.size(), target.port);
        if (parsed.ec != std::errc() || parsed.ptr != port.data() + port.size() || target.port < 1 || target.port > 65535) return std::nullopt;
        address = address.substr(0, colon);
    }
    if (address.empty() || app.empty()) return std::nullopt;
    target.host = address;
    target.app = app;
    target.key = key;
    return target;
}

class Session {
public:
    enum class State { Handshake, Connecting, Publishing, Live, Failed };

private:
    static constexpr std::size_t handshakeSize = 1536, outputChunk = 4096, maximumMessage = 1 << 20;
    enum Message : std::uint8_t { SetChunkSize = 1, Abort = 2, Acknowledgement = 3, UserControl = 4, WindowSize = 5, PeerBandwidth = 6,
        AudioData = 8, VideoData = 9, DataAmf0 = 18, CommandAmf0 = 20 };

    struct Incoming {
        std::uint32_t length = 0;
        std::uint8_t type = 0;
        bool extended = false;
        Bytes body;
    };

    Target target_;
    State state_ = State::Handshake;
    CodecSet codecs_;
    std::string error_;
    Bytes input_, output_;
    std::map<std::uint32_t, Incoming> streams_;
    std::size_t inputChunk_ = 128;
    std::uint32_t streamId_ = 0, window_ = 0, received_ = 0, acknowledged_ = 0;

    void message(int channel, Message type, std::uint32_t ms, std::uint32_t stream, View body) {
        const bool extended = ms >= 0xFFFFFF; // From 4 h 39 min onwards.
        output_.push_back(static_cast<std::uint8_t>(channel));
        flv::number(output_, extended ? 0xFFFFFF : ms, 3);
        flv::number(output_, static_cast<std::uint32_t>(body.size()), 3);
        output_.push_back(type);
        for (int shift = 0; shift < 32; shift += 8) output_.push_back(static_cast<std::uint8_t>(stream >> shift)); // Little-endian.
        while (true) {
            if (extended) flv::number(output_, ms, 4);
            const auto part = body.first(std::min(body.size(), outputChunk));
            flv::append(output_, part);
            body = body.subspan(part.size());
            if (body.empty()) return;
            output_.push_back(static_cast<std::uint8_t>(0xC0 | channel));
        }
    }
    void control(Message type, std::uint32_t value) {
        Bytes body;
        flv::number(body, value, 4);
        message(2, type, 0, 0, body);
    }
    void command(std::initializer_list<Value> values, std::uint32_t stream = 0) {
        Bytes body;
        for (const auto& value : values) amf::write(body, value);
        message(3, CommandAmf0, 0, stream, body);
    }

    void fail(std::string_view code, std::string_view description) {
        error_ = std::string(code) + (description.empty() ? "" : ": ") + std::string(description);
        // Some servers repeat the key in the error. It must not reach a log.
        for (auto at = error_.find(target_.key); !target_.key.empty() && at != std::string::npos; at = error_.find(target_.key, at + 3))
            error_.replace(at, target_.key.size(), "***");
        state_ = State::Failed;
    }

    void connect() {
        control(SetChunkSize, outputChunk);
        const auto capability = Value::object({{"hvc1", 2}, {"av01", 2}}); // 2: it can encode.
        command({"connect", 1, Value::object({{"app", target_.app.c_str()}, {"type", "nonprivate"},
            {"flashVer", "FMLE/3.0 (compatible; Quest Broadcast)"}, {"tcUrl", target_.url().c_str()},
            {"fourCcList", Value::array({"av01", "hvc1"})}, {"videoFourCcInfoMap", capability}})});
        state_ = State::Connecting;
    }

    // Numbers arrive as double from the network.
    static std::uint32_t integer(const Value& value) { return value.number >= 0 && value.number < 4294967295.0 ? static_cast<std::uint32_t>(value.number) : 0; }

    void acceptCodecs(const Value& reply) {
        const auto add = [&](std::string_view code) {
            codecs_.hevc |= code == "hvc1" || code == "*";
            codecs_.av1 |= code == "av01" || code == "*";
        };
        if (const auto* list = reply.find("fourCcList")) for (const auto& item : list->fields) add(item.second.text);
        if (const auto* map = reply.find("videoFourCcInfoMap"))
            for (const auto& [code, mask] : map->fields) if (integer(mask) & 5) add(code); // Decodes or forwards.
    }

    void handleCommand(View body) {
        amf::Reader reader(body);
        std::vector<Value> values;
        while (reader.more() && values.size() < 8) values.push_back(reader.read());
        if (values.size() < 2) return;
        const auto& name = values[0].text;
        const auto transaction = integer(values[1]);
        // The reply may be split between the two objects.
        const Value empty;
        const Value& properties = values.size() > 2 ? values[2] : empty;
        const Value& information = values.size() > 3 ? values[3] : empty;
        if (name == "_error" && (transaction == 1 || transaction == 4)) {
            fail(information.string("code").empty() ? "Connection rejected" : information.string("code"), information.string("description"));
        } else if (name == "_result" && transaction == 1 && state_ == State::Connecting) {
            codecs_ = knownCodecs(target_.host);
            acceptCodecs(properties);
            acceptCodecs(information);
            const auto key = std::string_view(target_.key);
            command({"releaseStream", 2, Value(), key});
            command({"FCPublish", 3, Value(), key});
            command({"createStream", 4, Value()});
            state_ = State::Publishing;
        } else if (name == "_result" && transaction == 4 && state_ == State::Publishing) {
            streamId_ = integer(information);
            command({"publish", 5, Value(), std::string_view(target_.key), "live"}, streamId_);
        } else if (name == "onStatus") {
            const auto code = information.string("code");
            if (information.string("level") == "error") fail(code, information.string("description"));
            else if (code == "NetStream.Publish.Start" && state_ == State::Publishing) state_ = State::Live;
        } else if (name == "close") fail("The server closed the broadcast", {});
    }

    void handle(std::uint8_t type, View body) {
        const auto value = [&](std::size_t at) {
            std::uint32_t result = 0;
            for (std::size_t i = at; i < at + 4 && i < body.size(); ++i) result = result << 8 | body[i];
            return result;
        };
        if (type == CommandAmf0) handleCommand(body);
        else if (body.size() < 4) return;
        else if (type == SetChunkSize) {
            const auto size = value(0) & 0x7FFFFFFF;
            if (size == 0) fail("Invalid RTMP response", {});
            else inputChunk_ = size;
        } else if (type == Abort) {
            if (const auto it = streams_.find(value(0)); it != streams_.end()) it->second.body.clear();
        } else if (type == WindowSize) window_ = value(0);
        else if (type == PeerBandwidth) control(WindowSize, value(0));
        else if (type == UserControl && body.size() >= 6 && body[0] == 0 && body[1] == 6) { // Ping.
            Bytes pong{0, 7};
            flv::append(pong, body.subspan(2, 4));
            message(2, UserControl, 0, 0, pong);
        }
    }

    // Processes a complete chunk from the start of `data`. 0: bytes are missing.
    std::size_t chunk(View data) {
        std::size_t at = 1;
        const auto need = [&](std::size_t count) { return data.size() >= at + count; };
        const auto number = [&](std::size_t bytes) {
            std::uint32_t result = 0;
            while (bytes-- > 0) result = result << 8 | data[at++];
            return result;
        };
        if (data.empty()) return 0;
        const int format = data[0] >> 6;
        std::uint32_t channel = data[0] & 0x3F;
        if (channel < 2) {
            const std::size_t bytes = channel + 1;
            if (!need(bytes)) return 0;
            channel = 64 + data[at] + (bytes == 2 ? data[at + 1] * 256u : 0);
            at += bytes;
        }
        static constexpr std::array<std::size_t, 4> headers{11, 7, 3, 0};
        if (!need(headers[format])) return 0;
        if (streams_.size() > 64 && !streams_.contains(channel)) { fail("Invalid RTMP response", {}); return 0; }
        auto stream = streams_[channel]; // Copy: it is only stored if the chunk is complete.
        if (format < 3) stream.extended = number(3) == 0xFFFFFF;
        if (format < 2) { stream.length = number(3); stream.type = data[at++]; }
        if (format == 0) at += 4;
        if (stream.extended) { if (!need(4)) return 0; at += 4; }
        if (stream.length > maximumMessage) { fail("Invalid RTMP response", {}); return 0; }
        const auto size = std::min<std::size_t>(stream.length - std::min<std::size_t>(stream.length, stream.body.size()), inputChunk_);
        if (!need(size)) return 0;
        flv::append(stream.body, data.subspan(at, size));
        const bool complete = stream.body.size() >= stream.length;
        const Bytes body = complete ? std::exchange(stream.body, {}) : Bytes();
        streams_[channel] = std::move(stream);
        if (complete) handle(streams_[channel].type, body);
        return at + size;
    }

public:
    explicit Session(Target target) : target_(std::move(target)) {
        output_.assign(1 + handshakeSize, 0);
        output_[0] = 3;
        std::minstd_rand random{std::random_device{}()};
        for (std::size_t i = 9; i < output_.size(); ++i) output_[i] = static_cast<std::uint8_t>(random());
    }

    State state() const { return state_; }
    const std::string& error() const { return error_; } // Without the key.
    CodecSet codecs() const { return codecs_; } // Valid from State::Live.

    void receive(View data) {
        if (state_ == State::Failed) return;
        flv::append(input_, data);
        std::size_t used = 0;
        if (state_ == State::Handshake) {
            if (input_.size() < 1 + 2 * handshakeSize) return;
            if (input_[0] != 3) return fail("The server does not speak RTMP", {});
            flv::append(output_, View(input_).subspan(1, handshakeSize)); // C2 repeats S1.
            used = 1 + 2 * handshakeSize;
            connect();
        }
        while (state_ != State::Failed) {
            const auto size = chunk(View(input_).subspan(used));
            if (size == 0) break;
            used += size;
        }
        input_.erase(input_.begin(), input_.begin() + static_cast<std::ptrdiff_t>(used));
        received_ += static_cast<std::uint32_t>(data.size());
        if (window_ != 0 && received_ - acknowledged_ >= window_ / 2) {
            acknowledged_ = received_;
            control(Acknowledgement, received_);
        }
    }

    // What has to be sent to the server, in order.
    Bytes takeOutput() { return std::exchange(output_, {}); }

    void metadata(const VideoSettings& video, Codec codec, int audioKbps, int audioHz) {
        double id = 7;
        if (codec != Codec::H264) { id = 0; for (const char c : fourCc(codec)) id = id * 256 + c; }
        std::vector<std::pair<std::string, Value>> fields{{"width", video.width}, {"height", video.height}, {"framerate", video.fps},
            {"videocodecid", id}, {"videodatarate", video.bitrateKbps(codec)}, {"encoder", "Quest Broadcast"}};
        if (audioKbps > 0) fields.insert(fields.end(), {{"audiocodecid", 10}, {"audiodatarate", audioKbps}, {"audiosamplerate", audioHz}, {"stereo", true}});
        Bytes body;
        for (const auto& value : {Value("@setDataFrame"), Value("onMetaData"), Value::object(std::move(fields))}) amf::write(body, value);
        message(4, DataAmf0, 0, streamId_, body);
    }
    void sendVideo(std::uint32_t ms, View body) { message(6, VideoData, ms, streamId_, body); }
    void sendAudio(std::uint32_t ms, View body) { message(4, AudioData, ms, streamId_, body); }

    // Orderly close: the server ends the broadcast without waiting for it to time out.
    void close() {
        if (state_ != State::Live) return;
        command({"FCUnpublish", 6, Value(), std::string_view(target_.key)});
        command({"deleteStream", 7, Value(), static_cast<double>(streamId_)});
    }
};

}
