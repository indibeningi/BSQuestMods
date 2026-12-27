#include "compressor.hpp"
#include <future>
#include <chrono>
#include <iostream>
#include <thread>
using namespace std::chrono_literals;
void check(bool v, const char* message) { if (!v) throw std::runtime_error(message); }
int main() {
    try {
        std::atomic_bool cancel{false};
        auto read = qmc::holdAudioLoad();
        auto write = std::async(std::launch::async, [&] { return qmc::holdAudioWrite(cancel); });
        check(write.wait_for(50ms) == std::future_status::timeout, "Writer raced an active audio load");
        std::async(std::launch::async, [held = std::move(read)]() mutable { held.reset(); }).get();
        check(write.wait_for(1s) == std::future_status::ready, "Writer did not resume after loading");
        auto exclusive = write.get();
        auto nextRead = std::async(std::launch::async, [] { return qmc::holdAudioLoad(); });
        check(nextRead.wait_for(50ms) == std::future_status::timeout, "Reader raced an atomic replacement");
        exclusive.reset();
        check(nextRead.wait_for(1s) == std::future_status::ready, "Reader did not resume");
        read = nextRead.get();
        cancel = true;
        bool rejected = false;
        try { qmc::holdAudioWrite(cancel); } catch (...) { rejected = true; }
        check(rejected, "Cancellation ignored while audio was loading");
        qmc::cancelAudioLoads();
        cancel = false;
        auto afterRestart = qmc::holdAudioWrite(cancel);
        afterRestart.reset(); read.reset();
        check(bool(qmc::holdAudioWrite(cancel)), "Stale load corrupted restart bookkeeping");
        {
            qmc::setBackgroundPaused(true);
            auto background = std::async(std::launch::async, [&] { qmc::backgroundCheckpoint(cancel); });
            const auto state = background.wait_for(50ms);
            qmc::setBackgroundPaused(false);
            const auto resumed = background.wait_for(1s);
            background.get();
            check(state == std::future_status::timeout && resumed == std::future_status::ready,
                  "Gameplay did not pause/resume background work");
        }
        {
            read = qmc::holdAudioLoad();
            auto background = std::async(std::launch::async, [&] { qmc::backgroundCheckpoint(cancel); });
            const auto state = background.wait_for(50ms);
            read.reset();
            const auto resumed = background.wait_for(1s);
            background.get();
            check(state == std::future_status::timeout && resumed == std::future_status::ready,
                  "Audio loading did not pause/resume encoding");
        }
        {
            qmc::setBackgroundPaused(true);
            auto background = std::async(std::launch::async, [&] {
                try { qmc::backgroundCheckpoint(cancel); return false; } catch (...) { return true; }
            });
            cancel = true;
            const auto cancelled = background.wait_for(1s);
            qmc::setBackgroundPaused(false);
            const auto rejected = background.get();
            check(cancelled == std::future_status::ready && rejected,
                  "Cancellation stalled while background work was paused");
            cancel = false;
        }
        {
            qmc::setBackgroundGameplay(true);
            std::promise<void> firstSlice;
            auto first = firstSlice.get_future();
            auto background = std::async(std::launch::async, [&] {
                qmc::backgroundCheckpoint(cancel);
                std::this_thread::sleep_for(8ms);
                firstSlice.set_value();
                qmc::backgroundCheckpoint(cancel);
            });
            first.wait();
            const auto paced = background.wait_for(30ms);
            // Waiting for a gameplay time slice must never hold the audio gate.
            auto audio = std::async(std::launch::async, [] { return qmc::holdAudioLoad(); });
            const auto audioReady = audio.wait_for(100ms);
            auto lease = audio.get(); lease.reset();
            qmc::setBackgroundGameplay(false);
            const auto resumed = background.wait_for(1s);
            background.get();
            check(paced == std::future_status::timeout && audioReady == std::future_status::ready &&
                  resumed == std::future_status::ready,
                  "Gameplay pacing blocked audio loads or did not resume promptly in menus");
        }
        {
            qmc::setBackgroundGameplay(true);
            std::promise<void> firstSlice;
            auto first = firstSlice.get_future();
            auto background = std::async(std::launch::async, [&] {
                qmc::backgroundCheckpoint(cancel);
                std::this_thread::sleep_for(8ms); firstSlice.set_value();
                try { qmc::backgroundCheckpoint(cancel); return false; } catch (...) { return true; }
            });
            first.wait(); cancel = true;
            const auto stopped = background.wait_for(1s);
            qmc::setBackgroundGameplay(false);
            check(stopped == std::future_status::ready && background.get(),
                  "Gameplay pacing ignored cancellation");
            cancel = false;
        }
        {
            qmc::setBackgroundGameplay(true);
            const auto started = std::chrono::steady_clock::now();
            for (int i = 0; i < 5; ++i) {
                qmc::backgroundCheckpoint(cancel);
                std::this_thread::sleep_for(8ms);
            }
            const auto elapsed = std::chrono::steady_clock::now() - started;
            qmc::setBackgroundGameplay(false);
            check(elapsed >= 300ms, "Gameplay worker ran without its time budget");
        }
        {
            qmc::setBackgroundPowerPaused(true);
            auto background=std::async(std::launch::async,[&]{qmc::backgroundCheckpoint(cancel);});
            auto writer=std::async(std::launch::async,[&]{return qmc::holdAudioWrite(cancel);});
            const auto paused=background.wait_for(40ms),writePaused=writer.wait_for(40ms);
            qmc::setBackgroundPaused(false); // Menu updates must not lift the power gate.
            check(qmc::backgroundPowerPaused()&&qmc::backgroundPaused(),"Scene update lost power pause");
            qmc::setBackgroundPowerPaused(false);
            const auto resumed=background.wait_for(1s);background.get();auto lease=writer.get();lease.reset();
            check(paused==std::future_status::timeout&&writePaused==std::future_status::timeout&&resumed==std::future_status::ready,"Power pause failed to gate work and commit");
        }
        {
            qmc::setBackgroundPowerPaused(true);
            auto background=std::async(std::launch::async,[&]{try{qmc::backgroundCheckpoint(cancel);return false;}catch(...){return true;}});
            auto writer=std::async(std::launch::async,[&]{try{qmc::holdAudioWrite(cancel);return false;}catch(...){return true;}});
            // Power pauses must not prevent playing already available songs.
            auto reader=std::async(std::launch::async,[]{return qmc::holdAudioLoad();});
            const auto playbackReady=reader.wait_for(1s);
            cancel=true;
            const auto workCancelled=background.wait_for(1s),writeCancelled=writer.wait_for(1s);
            qmc::setBackgroundPowerPaused(false);
            const bool rejectedWork=background.get(),rejectedWrite=writer.get();auto lease=reader.get();lease.reset();
            cancel=false;
            check(playbackReady==std::future_status::ready&&workCancelled==std::future_status::ready&&writeCancelled==std::future_status::ready&&rejectedWork&&rejectedWrite,
                "Power pause blocked playback or ignored cancellation");
        }
        {
            static std::atomic_bool refreshing{true};
            qmc::setBackgroundYield([]() noexcept { return refreshing.load(); });
            auto background=std::async(std::launch::async,[&]{qmc::backgroundCheckpoint(cancel);});
            auto writer=std::async(std::launch::async,[&]{return qmc::holdAudioWrite(cancel);});
            // Playing a song never waits for the song list.
            auto reader=std::async(std::launch::async,[]{return qmc::holdAudioLoad();});
            const auto playable=reader.wait_for(1s);reader.get().reset();
            const auto held=background.wait_for(60ms),writeHeld=writer.wait_for(60ms);
            refreshing=false;
            const auto resumed=background.wait_for(1s);background.get();writer.get().reset();
            refreshing=true;
            auto stopped=std::async(std::launch::async,[&]{try{qmc::backgroundCheckpoint(cancel);return false;}catch(...){return true;}});
            cancel=true;const auto cancelled=stopped.wait_for(1s);refreshing=false;const bool rejected=stopped.get();
            cancel=false;qmc::setBackgroundYield(nullptr);
            check(playable==std::future_status::ready&&held==std::future_status::timeout&&writeHeld==std::future_status::timeout&&resumed==std::future_status::ready,
                "Work did not wait for the song list, or did not continue");
            check(cancelled==std::future_status::ready&&rejected,"Work waiting for the song list ignored cancellation");
        }
        std::cout << "Audio exclusion, cross-thread completion, gameplay pacing, load pause, power pause, cancellation and restart passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
