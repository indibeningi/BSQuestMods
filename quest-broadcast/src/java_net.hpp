#pragma once
// Connections with Android's network classes: they bring TLS and the system certificates.
#include "youtube.hpp"
#include <cstdint>
#include <functional>
#include <jni.h>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace broadcast::java {

void setVm(JavaVM* vm);

// One thread can write while another reads.
class Socket {
    std::mutex mutex_; // Only to swap the references.
    jobject socket_ = nullptr, input_ = nullptr, output_ = nullptr;

public:
    ~Socket() { close(); }
    bool connect(const std::string& host, int port, bool tls, std::string& error);
    bool write(std::span<const std::uint8_t> data);
    int read(std::span<std::uint8_t> buffer); // 0 or less: connection ended.
    void shutdown(); // Unblocks whoever is reading or writing.
    void close(); // When nobody uses it any more.
};

youtube::Response http(const youtube::Request& request);
// To a file, without holding it whole in memory. `progress` receives 0 to 1 and returns whether to continue.
bool download(const std::string& address, const std::string& path, std::int64_t limit, const std::function<bool(float)>& progress, std::string& error);
// Only loose files: it discards folders and paths.
bool unzip(const std::string& path, const std::string& folder, std::string& error);

}
