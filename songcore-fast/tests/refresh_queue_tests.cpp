#include "Utils/RefreshQueue.hpp"
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <vector>

using SongCore::Utils::RefreshQueue;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
int main() {
    try {
        RefreshQueue queue;
        RefreshQueue::Launcher launch = [](auto job) { return std::async(std::launch::async, std::move(job)); };
        std::promise<void> started, release;
        auto released = release.get_future().share();
        std::atomic<int> calls{0}, active{0};
        std::atomic<bool> overlap{false}, promoted{false};
        RefreshQueue::Job job = [&](bool full) {
            if (++active != 1) overlap = true;
            int call = ++calls;
            if (call == 1) { started.set_value(); released.wait(); }
            if (call == 2) promoted = full;
            --active;
        };
        auto first = queue.Request(false, job, launch);
        started.get_future().wait();
        check(queue.Busy(), "running batch not visible");
        std::vector<std::future<std::shared_future<void>>> callers;
        for (int i = 0; i < 16; ++i) callers.push_back(std::async(std::launch::async, [&, i] { return queue.Request(i == 7, job, launch); }));
        std::vector<std::shared_future<void>> results;
        for (auto& caller : callers) results.push_back(caller.get());
        release.set_value();
        first.get(); for (auto& result : results) result.get();
        check(calls == 2 && promoted && !overlap && !queue.Busy(), "requests not serialized/coalesced/promoted");
        auto failed = queue.Request(false, [](bool) { throw std::runtime_error("expected"); }, launch);
        bool rejected = false;
        try { failed.get(); } catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "worker error not propagated");
        queue.Request(false, [&](bool) { ++calls; }, launch).get();
        check(calls == 3 && !queue.Busy(), "queue did not recover after failure");
        RefreshQueue::Launcher badLaunch = [](auto) -> std::future<void> { throw std::runtime_error("launch failure"); };
        rejected = false;
        try { queue.Request(false, job, badLaunch).get(); } catch (...) { rejected = true; }
        check(rejected && !queue.Busy(), "launch failure left queue busy");
        // A callback may request another refresh while the first batch executes.
        queue.Request(false, [&](bool) {
            if (++calls == 4) queue.Request(true, job, launch);
        }, launch).get();
        check(calls == 5 && !queue.Busy(), "reentrant request lost");
        std::cout << "Refresh queue concurrency tests passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
