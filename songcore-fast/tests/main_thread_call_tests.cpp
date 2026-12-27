#include "Utils/MainThreadCall.hpp"
#include <condition_variable>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <utility>
using SongCore::Utils::MainThreadCall;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        auto disposed = std::make_shared<std::atomic<bool>>(false);
        int calls = 0;
        check(MainThreadCall(disposed, [] { return true; }, [](auto) { throw std::runtime_error("main-thread dispatch must be immediate"); }, [&] { ++calls; }), "main-thread call failed");
        std::mutex mutex; std::condition_variable ready; std::function<void()> queued;
        auto schedule = [&](auto job) { { std::lock_guard lock(mutex); queued = std::move(job); } ready.notify_one(); };
        auto take = [&] {
            std::unique_lock lock(mutex);
            if (!ready.wait_for(lock, std::chrono::seconds(2), [&] { return bool(queued); })) throw std::runtime_error("dispatch timeout");
            return std::exchange(queued, {});
        };
        auto completed = std::async(std::launch::async, [&] { return MainThreadCall(disposed, [] { return false; }, schedule, [&] { ++calls; }); });
        take()(); check(completed.get() && calls == 2, "worker call not completed");
        auto cancelled = std::async(std::launch::async, [&] { return MainThreadCall(disposed, [] { return false; }, schedule, [&] { ++calls; }); });
        auto stale = take(); disposed->store(true);
        check(cancelled.wait_for(std::chrono::seconds(2)) == std::future_status::ready && !cancelled.get(), "dispose blocked on a discarded scheduler callback");
        stale(); check(calls == 2, "stale callback ran after disposal");
        check(!MainThreadCall(disposed, [] { return true; }, schedule, [&] { ++calls; }), "disposed loader accepted work");
        disposed->store(false);
        std::atomic<bool> tokenCancelled{false};
        auto tokenTask = std::async(std::launch::async, [&] { return MainThreadCall(disposed, [] { return false; }, schedule, [&] { ++calls; }, [&] { return tokenCancelled.load(); }); });
        auto cancelledCallback = take(); tokenCancelled.store(true);
        check(tokenTask.wait_for(std::chrono::seconds(2)) == std::future_status::ready && !tokenTask.get(), "cancelled selection blocked on main thread");
        cancelledCallback(); check(calls == 2 && !disposed->load(), "selection cancellation ran stale work or disposed the whole loader");
        auto failed = std::async(std::launch::async, [&] { return MainThreadCall(disposed, [] { return false; }, schedule, [] { throw std::runtime_error("expected"); }); });
        take()(); bool rejected = false; try { failed.get(); } catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "callback failure was lost");
        std::cout << "Main-thread dispatch, cancellation, stale callbacks and error propagation passed\n";
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
