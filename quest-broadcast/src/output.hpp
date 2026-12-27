#pragma once
// Where the broadcast goes: an RTMP(S) server or an FLV file for tests.
#include "java_net.hpp"
#include "rtmp.hpp"
#include "send_queue.hpp"
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace broadcast {

struct StreamInfo {
    VideoSettings video;
    Codec codec;
    int audioKbps, audioHz; // 0: no sound.
};

class Output {
protected:
    std::string error_;

public:
    virtual ~Output() = default;
    // They block, so they are only called from the broadcaster threads. Can be opened again after a dropout.
    virtual bool open() = 0;
    virtual CodecSet codecs() const = 0;
    virtual void begin(const StreamInfo& info) = 0;
    virtual bool write(Packet::Kind kind, std::uint32_t ms, flv::View body) = 0;
    virtual void close() = 0;
    // From any thread: unblocks whatever is waiting.
    virtual void abort() {}
    const std::string& error() const { return error_; }
};

class FileOutput : public Output {
    std::string path_;
    std::FILE* file_ = nullptr;

public:
    explicit FileOutput(std::string path) : path_(std::move(path)) {}
    ~FileOutput() override { close(); }
    bool open() override;
    CodecSet codecs() const override { return {true, true}; }
    void begin(const StreamInfo& info) override;
    bool write(Packet::Kind kind, std::uint32_t ms, flv::View body) override;
    void close() override;
};

class RtmpOutput : public Output {
public:
    // Asked on every connection: a YouTube broadcast may have ended meanwhile.
    // Empty if not possible, with the reason in `error`.
    using Resolve = std::function<std::optional<rtmp::Target>(std::string& error)>;
    explicit RtmpOutput(Resolve resolve) : resolve_(std::move(resolve)) {}
    ~RtmpOutput() override { close(); }
    bool open() override;
    CodecSet codecs() const override { return codecs_; }
    void begin(const StreamInfo& info) override;
    bool write(Packet::Kind kind, std::uint32_t ms, flv::View body) override;
    void close() override;
    void abort() override { socket_.shutdown(); }

private:
    bool flush(); // With mutex_ held.
    void read();

    Resolve resolve_;
    java::Socket socket_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<rtmp::Session> session_;
    std::thread reader_;
    bool lost_ = false, accepted_ = false;
    CodecSet codecs_;
};

}
