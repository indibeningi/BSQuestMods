#pragma once
#include "sync.hpp"
#include <memory>
namespace qls::android {
void initialize();
bool protectionActive();
// True while the game is not the app in front. Android kills processes that
// keep using CPU there; asleep with the game in front does not count.
bool inBackground();
Download downloader();
// Lifetime bounds the partial wake lock; native worker remains independent of Unity frames.
class Awake {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Awake();
    ~Awake();
    Awake(const Awake&) = delete;
};
}
