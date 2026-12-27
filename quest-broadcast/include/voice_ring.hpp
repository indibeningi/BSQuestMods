#pragma once
// Voice (microphone or chat reading) added to the game sound. One thread writes, the encoder's
// reads, and neither waits: if voice is missing it is filled with silence.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace broadcast {

// Game sample with its volume in the stream.
inline std::int16_t gameSample(float sample, float volume) { return static_cast<std::int16_t>(std::clamp(sample * volume, -1.f, 1.f) * 32767); }

class VoiceRing {
    std::vector<float> samples_;
    std::size_t latency_; // Queued samples beyond which old ones are dropped.
    std::atomic<std::size_t> head_{0}, tail_{0}; // They only grow.
    std::atomic<bool> clear_{false};

public:
    // `latency` 0: nothing is ever dropped, for voices that arrive all at once.
    VoiceRing(std::size_t capacity, std::size_t latency) : samples_(capacity), latency_(latency) {}

    std::size_t push(std::span<const float> data) {
        const auto tail = tail_.load(std::memory_order_relaxed);
        const auto count = std::min(data.size(), samples_.size() - (tail - head_.load(std::memory_order_acquire)));
        for (std::size_t i = 0; i < count; ++i) samples_[(tail + i) % samples_.size()] = data[i];
        tail_.store(tail + count, std::memory_order_release);
        return count;
    }
    void clear() { clear_ = true; } // From any thread.

    // Adds to both channels without exceeding the maximum.
    void mix(std::span<std::int16_t> stereo) {
        auto head = head_.load(std::memory_order_relaxed);
        const auto tail = tail_.load(std::memory_order_acquire);
        if (clear_.exchange(false)) head = tail;
        const auto wanted = stereo.size() / 2;
        // The microphone clock and the game clock differ: without this the voice would lag more and more.
        if (latency_ != 0 && tail - head > latency_ + wanted) head = tail - latency_ / 2 - wanted;
        const auto count = std::min(wanted, tail - head);
        for (std::size_t i = 0; i < count; ++i) {
            const auto voice = static_cast<int>(samples_[(head + i) % samples_.size()] * 32767);
            for (int channel = 0; channel < 2; ++channel) {
                auto& sample = stereo[2 * i + static_cast<std::size_t>(channel)];
                sample = static_cast<std::int16_t>(std::clamp(sample + voice, -32768, 32767));
            }
        }
        head_.store(head + count, std::memory_order_release);
    }
};

}
