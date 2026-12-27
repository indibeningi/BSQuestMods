#include "downloads.hpp"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace qls {
Payload::Payload(uint64_t memory, std::filesystem::path spill, Admit admit)
    : memory_(memory), spill_(std::move(spill)), admit_(std::move(admit)) {}
Payload::~Payload() {
    if (!onDisk_) return;
    stream_.close();
    std::error_code ignored; std::filesystem::remove(spill_, ignored);
}
void Payload::moveToDisk() {
    if (spill_.empty()) throw std::runtime_error("Response too large for memory");
    if (std::filesystem::exists(spill_)) throw std::runtime_error("Download temporary exists");
    stream_.open(spill_, std::ios::binary);
    if (!stream_) throw std::runtime_error("Cannot create download file");
    onDisk_ = true;
    stream_.write(bytes_.data(), static_cast<std::streamsize>(bytes_.size()));
    std::string().swap(bytes_);
}
void Payload::expect(uint64_t length) {
    if (admit_) admit_(length);
    admitted_ = length;
    if (length > memory_) moveToDisk();
    else bytes_.reserve(static_cast<size_t>(length));
}
void Payload::write(const char* data, size_t size) {
    if (size_ + size > admitted_) {
        admitted_ = size_ + size + 1024 * 1024;
        if (admit_) admit_(admitted_);
    }
    if (!onDisk_ && size_ + size > memory_) moveToDisk();
    if (onDisk_) {
        stream_.write(data, static_cast<std::streamsize>(size));
        if (!stream_) throw std::runtime_error("Download write failed");
    } else bytes_.append(data, size);
    size_ += size;
}
void Payload::finish() {
    if (!onDisk_) return;
    stream_.close();
    if (!stream_) throw std::runtime_error("Download write failed");
}

Downloads::Downloads(const Download& network, uint64_t budget, uint64_t limit, std::function<void()> pause, Payload::Admit room)
    : network_(network), budget_(budget), limit_(limit), pause_(std::move(pause)), room_(std::move(room)) {}
Downloads::~Downloads() {
    { std::lock_guard guard(mutex_); stop_ = true; }
    changed_.notify_all();
    for (auto& thread : threads_) thread.join();
}
void Downloads::forget(std::map<std::string, Job>::iterator job) {
    used_ -= job->second.reserved;
    jobs_.erase(job);
}
void Downloads::plan(const std::vector<std::string>& urls) {
    std::lock_guard guard(mutex_);
    for (auto job = jobs_.begin(); job != jobs_.end();) {
        const auto current = job++;
        if (current->second.state != State::loading && std::find(urls.begin(), urls.end(), current->first) == urls.end()) forget(current);
    }
    queue_.clear();
    for (const auto& url : urls) {
        const auto [job, added] = jobs_.try_emplace(url);
        if (job->second.state == State::waiting && std::find(queue_.begin(), queue_.end(), url) == queue_.end()) queue_.push_back(url);
    }
    // Three transfers here and one in the caller are kind to BeatSaver.
    while (threads_.size() < std::min<size_t>(3, queue_.size()))
        try { threads_.emplace_back([this] { work(); }); }
        catch (const std::system_error&) { break; }
    changed_.notify_all();
}
void Downloads::work() {
    std::unique_lock guard(mutex_);
    while (true) {
        // With a limit on purpose: the plain wait() would be taken from SongCore's
        // library, and a SongCore update that lacks it would stop this mod from loading.
        while (!stop_ && queue_.empty()) changed_.wait_for(guard, std::chrono::seconds(5));
        if (stop_) return;
        const auto url = queue_.front(); queue_.pop_front();
        const auto found = jobs_.find(url);
        if (found == jobs_.end() || found->second.state != State::waiting) continue;
        auto& job = found->second; // map nodes stay put, and a loading job is never erased
        job.state = State::loading;
        guard.unlock();
        std::shared_ptr<Payload> body;
        try {
            if (pause_) pause_();
            body = std::make_shared<Payload>(budget_, std::filesystem::path{}, [&](uint64_t size) {
                if (room_) room_(size);
                std::lock_guard inner(mutex_);
                if (used_ - job.reserved + size > budget_) throw std::runtime_error("No memory for downloading ahead");
                used_ += size - job.reserved; job.reserved = size;
            });
            network_(url, *body, limit_, stop_);
            body->finish();
        } catch (...) { body.reset(); }
        guard.lock();
        job.body = std::move(body);
        job.state = job.body ? State::ready : State::failed;
        if (!job.body) { used_ -= job.reserved; job.reserved = 0; }
        changed_.notify_all();
    }
}
std::shared_ptr<Payload> Downloads::take(const std::string& url, const std::atomic_bool& cancel) {
    std::unique_lock guard(mutex_);
    const auto job = jobs_.find(url);
    if (job == jobs_.end()) return nullptr;
    while (job->second.state == State::loading) {
        if (cancel) throw std::runtime_error("Cancelled");
        changed_.wait_for(guard, std::chrono::milliseconds(100));
    }
    auto body = std::move(job->second.body);
    forget(job);
    return body;
}
}
