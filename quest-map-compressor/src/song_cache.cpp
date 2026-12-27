#include "song_cache.hpp"

namespace qmc {
void SongCache::touch(Entry& entry) { recent.splice(recent.begin(), recent, entry.order); }

SongCache::Bytes SongCache::peek(const std::string& key) {
    std::lock_guard lock(mutex);
    const auto found = entries.find(key);
    if (found == entries.end()) return {};
    touch(found->second);
    return found->second.data;
}

SongCache::Bytes SongCache::get(const std::string& key, const Loader& load) {
    std::promise<Bytes> promise;
    std::shared_future<Bytes> pending;
    {
        std::lock_guard lock(mutex);
        if (const auto found = entries.find(key); found != entries.end()) {
            touch(found->second);
            return found->second.data;
        }
        if (const auto found = loading.find(key); found != loading.end()) pending = found->second;
        else loading.emplace(key, promise.get_future().share());
    }
    if (pending.valid()) return pending.get();
    try {
        auto data = std::make_shared<const std::vector<std::uint8_t>>(load());
        {
            std::lock_guard lock(mutex);
            loading.erase(key);
            recent.push_front(key);
            entries[key] = {data, recent.begin()};
            used += data->size();
            // The newest song always stays, even when it alone exceeds the budget.
            while (used > budget && recent.size() > 1) {
                const auto victim = entries.find(recent.back());
                used -= victim->second.data->size();
                entries.erase(victim);
                recent.pop_back();
            }
        }
        promise.set_value(data);
        return data;
    } catch (...) {
        {
            std::lock_guard lock(mutex);
            loading.erase(key);
        }
        promise.set_exception(std::current_exception());
        throw;
    }
}

void SongCache::clear() {
    std::lock_guard lock(mutex);
    entries.clear();
    recent.clear();
    used = 0;
}
std::size_t SongCache::bytes() const { std::lock_guard lock(mutex); return used; }
std::size_t SongCache::songs() const { std::lock_guard lock(mutex); return entries.size(); }
}
