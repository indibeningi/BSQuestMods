#pragma once
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>

namespace qmc {
// Own queued work independently of its waiter. Cancellation may discard work
// that has not started, but must never race cleanup against a running upload.
inline void mainThreadCall(const std::function<void(std::function<void()>)>& schedule,
                           const std::function<bool()>& cancelled,
                           std::function<void()> action,
                           std::chrono::milliseconds timeout = std::chrono::seconds(10),
                           const std::function<std::chrono::steady_clock::time_point()>& now = std::chrono::steady_clock::now) {
    struct State {
        std::mutex mutex;
        std::function<void()> action;
        std::promise<void> done;
        enum { pending, running, abandoned } phase = pending;
    };
    auto state = std::make_shared<State>();
    state->action = std::move(action);
    auto result = state->done.get_future();
    schedule([state] {
        std::function<void()> work;
        {
            std::lock_guard lock(state->mutex);
            if (state->phase != State::pending) return;
            state->phase = State::running;
            work = std::move(state->action);
        }
        try { work(); state->done.set_value(); }
        catch (...) { state->done.set_exception(std::current_exception()); }
    });
    // Production passes a clock that excludes application pause/focus loss.
    // Cancellation remains independent of that clock and works while paused.
    const auto deadline = now() + timeout;
    while (result.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
        const bool cancel = cancelled && cancelled();
        if (!cancel && now() < deadline) continue;
        std::function<void()> discarded;
        {
            std::lock_guard lock(state->mutex);
            if (state->phase != State::pending) continue;
            state->phase = State::abandoned;
            discarded = std::move(state->action);
        }
        throw std::runtime_error(cancel ? "Opus load cancelled" : "Unity audio upload timed out");
    }
    result.get();
}
}
