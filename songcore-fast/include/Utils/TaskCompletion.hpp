#pragma once
#include <exception>
#include <functional>
#include <utility>

namespace SongCore::Utils {
// Execute on one attached worker. Completion must be terminal even when native
// loading throws; an unobserved exception must not terminate the game process.
template<class Work, class Cancelled, class Complete, class Cancel, class Fault>
void CompleteTask(Work work, Cancelled cancelled, Complete complete, Cancel cancel, Fault fault) {
    try {
        if (cancelled()) { cancel(); return; }
        auto result = std::invoke(work);
        if (cancelled()) cancel(); else complete(std::move(result));
    } catch (const std::exception& error) {
        if (cancelled()) cancel(); else fault(error.what());
    } catch (...) {
        if (cancelled()) cancel(); else fault("Native song loading failed");
    }
}
}
