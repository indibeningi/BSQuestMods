#pragma once
#include <functional>
#include <future>
#include <memory>
#include <mutex>

namespace SongCore::Utils {
// At most one active batch and one coalesced pending batch. Full requests win.
// The launcher lets Quest attach its worker to IL2CPP and host tests use std::async.
class RefreshQueue {
    std::mutex mutex;
    bool running = false, pendingFull = false;
    std::shared_ptr<std::promise<void>> pending;
    std::shared_future<void> currentFuture, pendingFuture;
    std::future<void> worker;
public:
    using Job = std::function<void(bool)>;
    using Launcher = std::function<std::future<void>(std::function<void()>)>;
    std::shared_future<void> Request(bool full, Job job, const Launcher& launch) {
        std::unique_lock lock(mutex);
        if (running) {
            if (!pending) {
                pending = std::make_shared<std::promise<void>>();
                pendingFuture = pending->get_future().share();
                pendingFull = false;
            }
            pendingFull |= full;
            return pendingFuture;
        }
        running = true;
        auto first = std::make_shared<std::promise<void>>();
        currentFuture = first->get_future().share();
        try {
            worker = launch([this, first, full, job = std::move(job)]() mutable {
                std::shared_ptr<std::promise<void>> batch;
                std::exception_ptr firstError;
                for (;;) {
                    std::exception_ptr error;
                    try { job(full); }
                    catch (...) { error = std::current_exception(); if (!firstError) firstError = error; }
                    std::unique_lock lock(mutex);
                    if (batch) {
                        if (error) batch->set_exception(error); else batch->set_value();
                    }
                    if (!pending) {
                        if (firstError) first->set_exception(firstError); else first->set_value();
                        running = false;
                        break;
                    }
                    batch = std::move(pending);
                    full = pendingFull;
                    pendingFull = false;
                }
            });
        } catch (...) {
            running = false;
            first->set_exception(std::current_exception());
        }
        return currentFuture;
    }
    bool Busy() {
        std::lock_guard lock(mutex);
        return running;
    }
};
}
