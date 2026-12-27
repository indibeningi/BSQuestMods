#pragma once
// Queue between the encoders and the network thread. When the upload cannot keep up,
// video is dropped until the next keyframe; the game is never slowed down.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace broadcast {

struct Packet {
    enum class Kind : std::uint8_t { Audio, Video };
    Kind kind;
    bool keyframe;
    std::uint32_t ms;
    std::vector<std::uint8_t> body;
};

class SendQueue {
    // With audio, wait up to this long for the other stream to send them in order.
    static constexpr std::uint32_t interleaveMs = 250;

    std::mutex mutex_;
    std::condition_variable arrived_;
    std::deque<Packet> packets_;
    std::size_t bytes_ = 0;
    const std::size_t limit_;
    const bool interleave_;
    bool waitingKeyframe_ = false;

    void dropQueued(Packet::Kind kind, std::size_t incoming) {
        for (auto it = packets_.begin(); it != packets_.end();) {
            const bool fits = bytes_ + incoming <= limit_;
            if (it->kind != kind || (kind == Packet::Kind::Audio && fits)) { ++it; continue; }
            bytes_ -= it->body.size();
            it = packets_.erase(it);
            if (kind == Packet::Kind::Video) waitingKeyframe_ = true;
        }
    }
    bool ordered() const {
        if (packets_.empty()) return false;
        if (!interleave_ || packets_.back().ms - packets_.front().ms >= interleaveMs) return true;
        return std::any_of(packets_.begin(), packets_.end(), [&](const Packet& p) { return p.kind != packets_.front().kind; });
    }

public:
    explicit SendQueue(std::size_t limit, bool interleave = false) : limit_(limit), interleave_(interleave) {}

    // false: content has just been dropped. Time to request a keyframe and lower the bitrate.
    bool push(Packet packet) {
        std::lock_guard lock(mutex_);
        const bool video = packet.kind == Packet::Kind::Video;
        if (video && waitingKeyframe_ && !packet.keyframe) return true; // Already reported.
        bool complete = true;
        if (bytes_ + packet.body.size() > limit_) {
            complete = false;
            dropQueued(Packet::Kind::Video, packet.body.size());
            if (bytes_ + packet.body.size() > limit_) dropQueued(Packet::Kind::Audio, packet.body.size());
            // A keyframe gets in even if it exceeds the limit on its own.
            if (video && !packet.keyframe) { waitingKeyframe_ = true; return false; }
        }
        if (video && packet.keyframe) waitingKeyframe_ = false;
        bytes_ += packet.body.size();
        // Video takes longer to encode: it is placed by its timestamp.
        auto place = packets_.end();
        while (interleave_ && place != packets_.begin() && std::prev(place)->kind != packet.kind && std::prev(place)->ms > packet.ms) --place;
        packets_.insert(place, std::move(packet));
        arrived_.notify_one();
        return complete;
    }

    std::optional<Packet> pop(std::chrono::milliseconds wait = {}) {
        std::unique_lock lock(mutex_);
        arrived_.wait_for(lock, wait, [&] { return ordered(); });
        if (packets_.empty()) return std::nullopt;
        Packet packet = std::move(packets_.front());
        packets_.pop_front();
        bytes_ -= packet.body.size();
        return packet;
    }

    // After reconnecting only new data is valid, starting from a keyframe.
    void restart() {
        std::lock_guard lock(mutex_);
        packets_.clear();
        bytes_ = 0;
        waitingKeyframe_ = true;
    }

    // From 0 (empty) to 1 (about to drop video).
    float pressure() {
        std::lock_guard lock(mutex_);
        return static_cast<float>(bytes_) / static_cast<float>(limit_);
    }
};

// Goes down quickly when there are dropouts and up slowly when the network holds.
class Bitrate {
    const int target_, floor_;
    int current_;
    std::int64_t changed_ = -1'000'000;

public:
    Bitrate(int target, int floor) : target_(target), floor_(std::min(floor, target)), current_(target) {}
    int current() const { return current_; }
    int congested(std::int64_t ms) {
        if (ms - changed_ >= 2000) { current_ = std::max(floor_, current_ * 3 / 4); changed_ = ms; }
        return current_;
    }
    int healthy(std::int64_t ms) {
        if (current_ < target_ && ms - changed_ >= 30000) { current_ = std::min(target_, current_ + target_ / 10); changed_ = ms; }
        return current_;
    }
};

}
