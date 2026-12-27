#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace qmc {
// Downloaded songs, in memory only. Least recently used entries are dropped
// beyond the budget; anything still playing keeps its own reference.
class SongCache {
public:
    using Bytes = std::shared_ptr<const std::vector<std::uint8_t>>;
    using Loader = std::function<std::vector<std::uint8_t>()>;
    explicit SongCache(std::size_t budget) : budget(budget) {}
    // Blocks. Concurrent requests for one key share a single load; a failed load
    // is reported to all of them and not remembered.
    Bytes get(const std::string& key, const Loader& load);
    Bytes peek(const std::string& key);
    void clear();
    std::size_t bytes() const;
    std::size_t songs() const;
private:
    struct Entry { Bytes data; std::list<std::string>::iterator order; };
    void touch(Entry& entry);
    const std::size_t budget;
    mutable std::mutex mutex;
    std::map<std::string, Entry> entries;
    std::map<std::string, std::shared_future<Bytes>> loading;
    std::list<std::string> recent; // front = newest
    std::size_t used = 0;
};
}
