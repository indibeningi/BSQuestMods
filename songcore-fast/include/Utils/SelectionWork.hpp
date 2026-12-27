#pragma once

#include <chrono>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace SongCore::Utils {
class SelectionCancelled final : public std::exception {};

// A selection can be abandoned while waiting for another request or reading a
// large map. The callback belongs to this worker and never escapes its scope.
class SelectionWorkScope {
    inline static thread_local const std::function<bool()>* current = nullptr;
    const std::function<bool()>* previous;
    std::function<bool()> cancelled;
public:
    explicit SelectionWorkScope(std::function<bool()> shouldCancel)
        : previous(current), cancelled(std::move(shouldCancel)) { current = &cancelled; }
    ~SelectionWorkScope() { current = previous; }
    SelectionWorkScope(const SelectionWorkScope&) = delete;
    SelectionWorkScope& operator=(const SelectionWorkScope&) = delete;
    static void Check() {
        if (current && *current && (*current)()) throw SelectionCancelled{};
    }
};

class SelectionLocks {
    std::mutex mutex;
    std::unordered_map<std::string, std::weak_ptr<std::timed_mutex>> entries;
public:
    std::shared_ptr<std::timed_mutex> ForPath(const std::string& path) {
        std::lock_guard lock(mutex);
        // Only in-flight paths need locks. Avoid retaining the entire library.
        for (auto it = entries.begin(); it != entries.end();) {
            if (it->second.expired()) it = entries.erase(it); else ++it;
        }
        auto& entry = entries[path];
        auto result = entry.lock();
        if (!result) { result = std::make_shared<std::timed_mutex>(); entry = result; }
        return result;
    }
};

inline std::unique_lock<std::timed_mutex> LockSelection(std::timed_mutex& mutex) {
    std::unique_lock lock(mutex, std::defer_lock);
    do { SelectionWorkScope::Check(); } while (!lock.try_lock_for(std::chrono::milliseconds(5)));
    SelectionWorkScope::Check();
    return lock;
}
}
