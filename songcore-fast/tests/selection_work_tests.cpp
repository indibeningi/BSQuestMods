#include "Utils/SelectionWork.hpp"
#include "Utils/TaskCompletion.hpp"
#include <atomic>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace SongCore::Utils;
using namespace std::chrono_literals;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }

int main() {
    try {
        SelectionLocks locks;
        auto slow = locks.ForPath("slow-map"), same = locks.ForPath("slow-map"), next = locks.ForPath("selected-map");
        check(slow == same && slow != next, "different songs share a validation lock");
        std::unique_lock active(*slow);
        std::atomic<bool> cancel{false};
        std::promise<void> waiting;
        auto pending = std::async(std::launch::async, [&] {
            SelectionWorkScope scope([&] { return cancel.load(); });
            waiting.set_value();
            try { auto lock = LockSelection(*same); return false; }
            catch (const SelectionCancelled&) { return true; }
        });
        waiting.get_future().wait();
        { auto selected = LockSelection(*next); check(selected.owns_lock(), "current song waits for abandoned song"); }
        cancel = true;
        check(pending.wait_for(1s) == std::future_status::ready && pending.get(), "cancelled request stays blocked on map lock");
        active.unlock();
        {
            SelectionWorkScope outer([] { return true; });
            { SelectionWorkScope inner([] { return false; }); SelectionWorkScope::Check(); }
            bool stopped = false;
            try { SelectionWorkScope::Check(); } catch (const SelectionCancelled&) { stopped = true; }
            check(stopped, "nested cancellation scope failed to restore outer request");
        }
        SelectionWorkScope::Check();

        int worked = 0, completed = 0, cancelled = 0, faulted = 0;
        bool stop = true;
        auto run = [&](auto work) {
            CompleteTask(work, [&] { return stop; }, [&](int result) { check(result == 42, "wrong task result"); ++completed; },
                [&] { ++cancelled; }, [&](const char* message) { check(message && *message, "empty task error"); ++faulted; });
        };
        run([&] { ++worked; return 42; });
        check(worked == 0 && cancelled == 1, "already cancelled task executed work");
        stop = false;
        run([&] { ++worked; return 42; });
        run([&]() -> int { ++worked; throw std::runtime_error("read failed"); });
        run([&]() -> int { ++worked; throw 7; });
        run([&] { ++worked; stop = true; return 42; });
        stop = false;
        run([&]() -> int { ++worked; stop = true; throw std::runtime_error("cancelled read"); });
        check(completed == 1 && cancelled == 3 && faulted == 2 && worked == 5, "task completion is not terminal and cancellation-aware");
        std::cout << "Independent song locks, cancelled queue removal, scope lifetime and terminal task completion passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
