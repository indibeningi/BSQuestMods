#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace qmc {
std::uint64_t pcmStreamFailures() noexcept;
struct StreamInfo {
    std::uint32_t frames{};
    unsigned channels{};
};
struct StreamOptions {
    std::uint32_t blockFrames = 8192;
    unsigned blocks = 12;
    unsigned priority = 0; // Gameplay may use 1; previews use 0.
};
// Decoder methods are called exclusively by the service thread, never by an
// audio callback. read() returns frames, with zero denoting EOF; errors throw.
class StreamDecoder {
public:
    virtual ~StreamDecoder() = default;
    virtual StreamInfo info() const = 0;
    virtual void seek(std::uint32_t frame) = 0;
    virtual std::size_t read(std::span<float> interleaved) = 0;
};
class PcmStream {
public:
    using Factory = std::function<std::unique_ptr<StreamDecoder>()>;
    using Clock = std::chrono::steady_clock;
    PcmStream(StreamInfo info, Factory factory, StreamOptions options = {});
    ~PcmStream();
    PcmStream(const PcmStream&) = delete;
    PcmStream& operator=(const PcmStream&) = delete;

    // Audio API: bounded copies/zero-fill and lock-free atomics only. There is
    // no decoder call, allocation, mutex, condition-variable signal or wait.
    void read(std::span<float> output) noexcept;
    void seek(std::int64_t frame) noexcept;
    void requestAudio() noexcept; // Keep initial priming active on the load worker.
    void finishPriming() noexcept;
    bool priming() const noexcept;
    // Safe from Unity while callbacks/service run. Cleanup is performed later
    // by service(); true means PCM and decoder have already been released.
    bool retire() noexcept;

    StreamInfo info() const noexcept;
    std::size_t residentBytes() const noexcept;
    std::uint64_t underrunFrames() const noexcept;
    std::uint32_t bufferedFrames() const noexcept;
    bool failed() const noexcept;
    std::string error() const; // Non-audio thread only.

    // Service API: exactly one caller at a time (the pool, or a test harness).
    // observe records requests without opening/decoding. suspend releases idle
    // PCM/decoder only when no audio reader owns them; it never invalidates the
    // clip and the next read/seek can request fresh data.
    void observe(Clock::time_point now) noexcept;
    Clock::time_point lastActivity() const noexcept;
    bool wantsAudio() const noexcept;
    bool stopped() const noexcept;
    unsigned priority() const noexcept;
    std::uint64_t selectionOrder() const noexcept;
    bool suspend() noexcept;
    void service(unsigned maximumBlocks = 2) noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// One shared decoder worker. Cache entries retain only their small stream state
// after inactivity; at most residentLimit entries own PCM/decoders. Callbacks
// merely publish demand, so cached AudioClips can resume without new Tasks.
class PcmStreamPool {
public:
    explicit PcmStreamPool(unsigned residentLimit = 8,
                          std::chrono::milliseconds idle = std::chrono::milliseconds(1500));
    ~PcmStreamPool();
    PcmStreamPool(const PcmStreamPool&) = delete;
    PcmStreamPool& operator=(const PcmStreamPool&) = delete;
    void add(const std::shared_ptr<PcmStream>& stream);
    void retireAll(); // Non-audio thread; marks all registered streams stopped.
    std::size_t residentBytes() const noexcept;
    unsigned residentStreams() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
