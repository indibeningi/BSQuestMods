#pragma once
#include "compressor.hpp"
#include <algorithm>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>

namespace qmc {
// Runs task(0..count-1) on up to `workers` threads, the calling one included,
// and returns when all have ended. A task returning false stops new ones from
// starting, and so does an exception, which is thrown again here.
inline void forEachParallel(std::size_t count, unsigned workers, const std::function<bool(std::size_t)>& task) {
    std::atomic_size_t next{0};
    std::atomic_bool stop{false};
    std::mutex mutex;
    std::exception_ptr failure;
    const auto work = [&] {
        try {
            while (!stop) {
                const auto index = next.fetch_add(1);
                if (index >= count) return;
                if (!task(index)) stop = true;
            }
        } catch (...) {
            stop = true;
            std::lock_guard lock(mutex);
            if (!failure) failure = std::current_exception();
        }
    };
    std::vector<std::thread> helpers;
    for (std::size_t i = 1; i < std::min<std::size_t>(workers, count); ++i) {
        // Fewer threads than asked for only means going slower.
        try { helpers.emplace_back([&] { configureBackgroundThread(true); work(); }); }
        catch (const std::system_error&) { break; }
    }
    work();
    for (auto& helper : helpers) helper.join();
    if (failure) std::rethrow_exception(failure);
}
}
