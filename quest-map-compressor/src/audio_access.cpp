#include "compressor.hpp"
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <algorithm>
#include <chrono>
#include <limits>
#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace qmc {
namespace {
std::mutex gate;
std::condition_variable changed;
std::atomic_size_t readers{0};
std::atomic_bool paused{false};
std::atomic_bool powerPaused{false};
std::atomic_bool gameplay{false};
using BusyCheck = bool (*)() noexcept;
std::atomic<BusyCheck> busyCheck{nullptr};
bool yielding() { const auto check = busyCheck.load(std::memory_order_relaxed); return check && check(); }
unsigned policyEpoch = 0; // Guarded by gate.
bool writing = false;
thread_local bool helperThread = false;
struct ReadLease {
    bool active = false; // Guarded by gate.
    void release() {
        std::lock_guard lock(gate);
        if (active) { active = false; --readers; changed.notify_all(); }
    }
    ~ReadLease() { release(); }
};
std::vector<std::weak_ptr<ReadLease>> loads;
struct WriteLease {
    bool active = false;
    ~WriteLease() {
        if (!active) return;
        std::lock_guard lock(gate); writing = false; changed.notify_all();
    }
};
}
std::shared_ptr<void> holdAudioLoad() {
    auto lease = std::make_shared<ReadLease>();
    std::unique_lock lock(gate);
    changed.wait(lock, [] { return !writing; });
    if (loads.size() >= 256) std::erase_if(loads, [](const auto& item) { return item.expired(); });
    loads.push_back(lease);
    ++readers; lease->active = true;
    return lease;
}
std::shared_ptr<void> holdAudioWrite(std::atomic_bool& cancel) {
    auto lease = std::make_shared<WriteLease>();
    std::unique_lock lock(gate);
    while (writing || readers || paused || powerPaused || yielding()) {
        if (cancel) throw std::runtime_error("Cancelled while waiting for audio load");
        changed.wait_for(lock, std::chrono::milliseconds(25));
    }
    if (cancel) throw std::runtime_error("Cancelled before replacing audio");
    writing = true; lease->active = true;
    return lease;
}
void setBackgroundPaused(bool value) {
    std::lock_guard lock(gate);
    paused = value;
    changed.notify_all();
}
bool backgroundPaused() { return paused.load() || powerPaused.load(); }
void setBackgroundPowerPaused(bool value) {std::lock_guard lock(gate);powerPaused=value;changed.notify_all();}
bool backgroundPowerPaused(){return powerPaused.load();}
std::size_t activeAudioLoads() { return readers.load(); }
void setBackgroundGameplay(bool value) {
    std::lock_guard lock(gate);
    if (gameplay.exchange(value) != value) ++policyEpoch;
    changed.notify_all();
}
bool backgroundGameplay() { return gameplay.load(); }
void setBackgroundYield(bool (*busy)() noexcept) { busyCheck.store(busy, std::memory_order_relaxed); changed.notify_all(); }
void configureBackgroundThread(bool helper) {
    helperThread = helper;
#if defined(__linux__)
    // These settings affect only this worker, never Unity's gameplay threads.
    setpriority(PRIO_PROCESS, 0, 19);
#ifdef SYS_ioprio_set
    // IOPRIO_WHO_PROCESS=1, current thread=0, IOPRIO_CLASS_IDLE=3.
    // Some Android kernels disallow changing IO priority; CPU pacing still works.
    (void)syscall(SYS_ioprio_set, 1, 0, 3 << 13);
#endif
#endif
}
void backgroundCheckpoint(std::atomic_bool& cancel) {
    if (cancel) throw std::runtime_error("Cancelled");
    // The normal encoding path needs only atomic reads; a paused worker sleeps.
    if (!paused.load() && !powerPaused.load() && !readers.load() && !gameplay.load() && !yielding()) return;
    using Clock = std::chrono::steady_clock;
    struct Budget {
        unsigned epoch = std::numeric_limits<unsigned>::max();
        Clock::time_point start{};
    };
    thread_local Budget budget;
    constexpr auto period = std::chrono::milliseconds(100);
    constexpr auto allowance = std::chrono::milliseconds(4);
    std::unique_lock lock(gate);
    for (;;) {
        if (cancel) throw std::runtime_error("Cancelled while background work was paused");
        if (paused.load() || powerPaused.load() || readers.load() || yielding()) {
            changed.wait_for(lock, std::chrono::milliseconds(25));
            continue;
        }
        if (!gameplay.load()) return;
        if (helperThread) {
            changed.wait_for(lock, std::chrono::milliseconds(100));
            continue;
        }
        const auto now = Clock::now();
        if (budget.epoch != policyEpoch || now >= budget.start + period) {
            budget.epoch = policyEpoch;
            budget.start = now;
        }
        // A codec block can run past the allowance. The next checkpoint sleeps;
        // unused time never accumulates into a long burst after pausing.
        if (now < budget.start + allowance) return;
        changed.wait_until(lock, std::min(budget.start + period, now + std::chrono::milliseconds(25)));
    }
}
void cancelAudioLoads() {
    std::vector<std::shared_ptr<ReadLease>> pending;
    {
        std::lock_guard lock(gate);
        for (const auto& weak : loads) if (auto lease = weak.lock()) pending.push_back(std::move(lease));
        loads.clear();
    }
    for (auto& lease : pending) lease->release();
}
}
