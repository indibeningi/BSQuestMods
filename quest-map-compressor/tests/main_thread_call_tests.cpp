#include "main_thread_call.hpp"
#include "active_time_clock.hpp"
#include <atomic>
#include <iostream>
#include <thread>
using namespace std::chrono_literals;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
void pausedDeadlineTests() {
    using Clock = std::chrono::steady_clock;
    std::atomic<int64_t> milliseconds{0};
    qmc::ActiveTimeClock clock([&]{return Clock::time_point(std::chrono::milliseconds(milliseconds.load()));});
    clock.setFocused(true);
    std::function<void()> queued;
    std::promise<void> started;
    std::atomic_uint reads{0};
    bool ran = false;
    auto result = std::async(std::launch::async, [&] {
        qmc::mainThreadCall([&](auto work){queued=std::move(work);}, []{return false;}, [&]{ran=true;}, 10s, [&] {
            const auto now = clock.now();
            if (reads.fetch_add(1) == 0) started.set_value();
            return now;
        });
    });
    started.get_future().wait();
    milliseconds = 2000; clock.setFocused(true); // Duplicate event must not reset accumulated time.
    clock.setPaused(true);
    milliseconds = 22000; // Twenty seconds of legitimate application pause.
    clock.setFocused(false);
    clock.setPaused(false); // Resume alone must not bypass the remaining focus gate.
    const auto paused = result.wait_for(40ms);
    milliseconds = 24000; clock.setFocused(true);
    milliseconds = 31000; // Only nine seconds active: 2 before + 7 after the pause.
    const auto resumed = result.wait_for(40ms);
    queued(); result.get();
    check(paused == std::future_status::timeout && resumed == std::future_status::timeout && ran,
          "Application pause/focus loss consumed the upload deadline");
    check(clock.now().time_since_epoch() == 9s, "Active clock double counted pause or duplicate events");

    // A callback that is actually lost still fails after ten active seconds.
    qmc::ActiveTimeClock lostClock([&]{return Clock::time_point(std::chrono::milliseconds(milliseconds.load()));});
    lostClock.setFocused(true);
    std::promise<void> lostStarted;
    reads = 0;
    ran = false;
    auto lost = std::async(std::launch::async, [&] {
        try {
            qmc::mainThreadCall([&](auto work){queued=std::move(work);}, []{return false;}, [&]{ran=true;}, 10s, [&] {
                const auto now = lostClock.now();
                if (reads.fetch_add(1) == 0) lostStarted.set_value();
                return now;
            });
        } catch (const std::runtime_error& e) { return std::string(e.what()) == "Unity audio upload timed out"; }
        return false;
    });
    lostStarted.get_future().wait();
    milliseconds = 41001;
    const auto timedOut = lost.wait_for(500ms);
    queued();
    const bool expectedError = lost.get();
    check(timedOut == std::future_status::ready && expectedError && !ran, "Lost callback did not expire after active time");

    // Restart cancellation remains responsive even while the active clock is frozen.
    lostClock.setPaused(true);
    std::promise<void> cancelStarted;
    std::atomic_bool cancelled{false};
    reads = 0; ran = false;
    auto payload = std::make_shared<int>(1);
    std::weak_ptr<int> weak = payload;
    auto cancel = std::async(std::launch::async, [&, payload=std::move(payload)]() mutable {
        try {
            qmc::mainThreadCall([&](auto work){queued=std::move(work);}, [&]{return cancelled.load();},
                [&, payload=std::move(payload)]{ran=true;}, 10s, [&] {
                    const auto now = lostClock.now();
                    if (reads.fetch_add(1) == 0) cancelStarted.set_value();
                    return now;
                });
        } catch (const std::runtime_error& e) { return std::string(e.what()) == "Opus load cancelled"; }
        return false;
    });
    cancelStarted.get_future().wait(); cancelled = true;
    const auto cancelledStatus = cancel.wait_for(500ms);
    queued();
    const bool expectedCancellation = cancel.get();
    check(cancelledStatus == std::future_status::ready && expectedCancellation && !ran && weak.expired(),
          "Paused application blocked restart cancellation or retained the payload");
}
int main() {
    try {
        std::function<void()> queued;
        bool ran=false;
        qmc::mainThreadCall([](auto work){work();},[]{return false;},[&]{ran=true;});
        check(ran,"Immediate dispatch did not run");
        bool threw=false;
        try{qmc::mainThreadCall([](auto work){work();},[]{return false;},[]{throw std::runtime_error("action failed");});}
        catch(const std::runtime_error& e){threw=std::string(e.what())=="action failed";}
        check(threw,"Action error did not reach caller");
        ran=false;threw=false;
        auto captured=std::make_shared<int>(1);std::weak_ptr<int> weak=captured;
        try{qmc::mainThreadCall([&](auto work){queued=std::move(work);},[]{return true;},[&,capture=std::move(captured)]{ran=true;});}
        catch(const std::runtime_error&){threw=true;}
        check(threw&&weak.expired(),"Cancelled queue retained payload or did not finish");
        queued();check(!ran,"Cancelled upload ran after waiter returned");
        threw=false;
        try{qmc::mainThreadCall([&](auto work){queued=std::move(work);},[]{return false;},[&]{ran=true;},20ms);}
        catch(const std::runtime_error&){threw=true;}
        queued();check(threw&&!ran,"Lost scheduler callback did not time out safely");
        std::atomic_bool cancelled=false,finished=false;
        std::promise<void> entered,release;
        auto enteredFuture=entered.get_future(),releaseFuture=release.get_future();
        std::thread unity;
        auto caller=std::async(std::launch::async,[&]{
            qmc::mainThreadCall([&](auto work){unity=std::thread(std::move(work));},[&]{return cancelled.load();},[&]{entered.set_value();releaseFuture.wait();finished=true;},20ms);
        });
        enteredFuture.wait();cancelled=true;
        const auto status=caller.wait_for(60ms);
        release.set_value();caller.get();unity.join();
        check(status==std::future_status::timeout&&finished,"Cleanup raced a running Unity upload");
        pausedDeadlineTests();
        std::cout<<"Dispatch, failure propagation, payload release, active timeout, 20-second pause/resume and paused restart cancellation passed\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
