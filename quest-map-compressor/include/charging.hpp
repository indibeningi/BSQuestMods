#pragma once
#include <atomic>
#include <memory>
namespace qmc::android {
void initialize();
bool protectionActive();

// Watches a background job for as long as it lives, pausing it when the game is
// cached, hot or asleep without a wake lock. `keepAwake` allows holding that
// lock while charging. The native worker remains independent of Unity frames.
class Awake {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    explicit Awake(bool keepAwake=true);
    ~Awake();
    Awake(const Awake&) = delete;
};
}
