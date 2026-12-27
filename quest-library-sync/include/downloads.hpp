#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace qls {
// One response body. It stays in memory; only a body larger than `memory` goes to
// the spill file, which disappears with this object.
class Payload {
public:
    // Told the size before it is stored, and again if the body outgrows it.
    // Throwing refuses the download.
    using Admit = std::function<void(uint64_t)>;
    explicit Payload(uint64_t memory, std::filesystem::path spill = {}, Admit admit = {});
    ~Payload();
    Payload(const Payload&) = delete;
    Payload& operator=(const Payload&) = delete;
    void expect(uint64_t length);
    void write(const char* data, size_t size);
    void finish();
    uint64_t size() const { return size_; }
    bool onDisk() const { return onDisk_; }
    const std::string& bytes() const { return bytes_; }
    const std::filesystem::path& file() const { return spill_; }
private:
    void moveToDisk();
    uint64_t memory_, admitted_ = 0, size_ = 0;
    std::filesystem::path spill_;
    Admit admit_;
    std::string bytes_;
    std::ofstream stream_;
    bool onDisk_ = false;
};
// Writes one whole response into the payload; throws HttpError for HTTP failures.
using Download = std::function<void(const std::string& url, Payload& body, uint64_t limit, std::atomic_bool& cancel)>;

// Fetches what is needed next while the current map is being installed. Only
// memory is used, never more than `budget` bytes; what does not fit, or fails, is
// left to the caller, which downloads it itself and handles the error.
class Downloads {
public:
    Downloads(const Download& network, uint64_t budget, uint64_t limit, std::function<void()> pause, Payload::Admit room);
    ~Downloads();
    Downloads(const Downloads&) = delete;
    // The next URLs, in order. Anything obtained earlier and not listed is dropped.
    void plan(const std::vector<std::string>& urls);
    // Waits for a transfer in progress. Null: the caller has to download it.
    std::shared_ptr<Payload> take(const std::string& url, const std::atomic_bool& cancel);
private:
    enum class State { waiting, loading, ready, failed };
    struct Job { State state = State::waiting; uint64_t reserved = 0; std::shared_ptr<Payload> body; };
    void work();
    void forget(std::map<std::string, Job>::iterator job); // requires mutex_
    Download network_;
    const uint64_t budget_, limit_;
    std::function<void()> pause_;
    Payload::Admit room_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, Job> jobs_;
    std::deque<std::string> queue_;
    uint64_t used_ = 0;
    std::atomic_bool stop_{false};
    std::vector<std::thread> threads_;
};
}
