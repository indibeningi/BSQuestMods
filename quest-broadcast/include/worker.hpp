#pragma once
// A background thread that runs jobs one at a time.
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#ifdef __ANDROID__
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace broadcast {

class Worker {
    std::mutex mutex_;
    std::condition_variable added_;
    std::deque<std::function<void()>> jobs_;
    bool ending_ = false;
    std::thread thread_;

    void run() {
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 10); // The game always comes first.
#endif
        std::unique_lock lock(mutex_);
        while (true) {
            added_.wait(lock, [&] { return ending_ || !jobs_.empty(); });
            if (jobs_.empty()) return;
            auto job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            job();
            job = nullptr;
            lock.lock();
        }
    }

public:
    ~Worker() { // Finishes what is left. The mod's instances are never destroyed.
        { std::lock_guard lock(mutex_); ending_ = true; }
        added_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    // `limit`: with more jobs waiting, the oldest one is dropped. true if one was.
    bool post(std::function<void()> job, std::size_t limit = 0) {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) thread_ = std::thread(&Worker::run, this);
        const bool full = limit != 0 && jobs_.size() >= limit;
        if (full) jobs_.pop_front();
        jobs_.push_back(std::move(job));
        added_.notify_one();
        return full;
    }
    void clear() { std::lock_guard lock(mutex_); jobs_.clear(); }
};

}
