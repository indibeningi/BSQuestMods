#pragma once
#include <atomic>
#include <chrono>
#include <future>
#include <functional>
#include <memory>

namespace SongCore::Utils {
// A disposed loader must not wait forever for a scheduler discarded on restart.
// The queued closure retains the cancellation token and promise, not stack state.
template<class IsMain, class Schedule, class Job>
bool MainThreadCall(const std::shared_ptr<std::atomic<bool>>& disposed, IsMain isMain, Schedule schedule, Job job,
                    std::function<bool()> shouldCancel = {}) {
    if (disposed->load(std::memory_order_acquire) || (shouldCancel && shouldCancel())) return false;
    if (isMain()) { job(); return true; }
    auto cancelled = std::make_shared<std::atomic<bool>>(false);
    auto completed = std::make_shared<std::promise<void>>();
    auto finished = completed->get_future();
    schedule([disposed, completed, cancelled, job = std::move(job)] {
        try {
            if (!disposed->load(std::memory_order_acquire) && !cancelled->load(std::memory_order_acquire)) job();
            completed->set_value();
        } catch (...) { completed->set_exception(std::current_exception()); }
    });
    while (finished.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        if (disposed->load(std::memory_order_acquire) || (shouldCancel && shouldCancel())) {
            cancelled->store(true, std::memory_order_release);
            return false;
        }
    }
    finished.get();
    return !disposed->load(std::memory_order_acquire);
}
}
