#pragma once
// Lock-free queue for one producer and one consumer. Used by the texture and audio
// rings: with two index queues (free and ready) the render thread never waits;
// if there is no free slot, it drops the frame.
#include <array>
#include <atomic>
#include <cstddef>
#include <optional>

namespace broadcast {

template <class T, std::size_t Capacity>
class SpscQueue {
    std::array<T, Capacity + 1> items_{};
    std::atomic<std::size_t> head_{0}, tail_{0};

public:
    bool push(const T& value) {
        const auto tail = tail_.load(std::memory_order_relaxed);
        const auto following = (tail + 1) % items_.size();
        if (following == head_.load(std::memory_order_acquire)) return false;
        items_[tail] = value;
        tail_.store(following, std::memory_order_release);
        return true;
    }

    std::optional<T> pop() {
        const auto head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) return std::nullopt;
        T value = items_[head];
        head_.store((head + 1) % items_.size(), std::memory_order_release);
        return value;
    }
};

}
