#include "map_files.hpp"
#include "storage.hpp"
#include "work_error.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace qmc {
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
class Sha256 {
    std::array<std::uint32_t, 8> h{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    std::array<unsigned char, 64> block{};
    std::size_t used = 0;
    std::uint64_t bytes = 0;
    void transform() {
        static constexpr std::array<std::uint32_t, 64> k{
            0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
            0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
            0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
            0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
            0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
            0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
            0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
            0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i=0; i<16; ++i)
            w[i] = (std::uint32_t(block[4*i])<<24) | (std::uint32_t(block[4*i+1])<<16) | (std::uint32_t(block[4*i+2])<<8) | block[4*i+3];
        for (std::size_t i=16; i<64; ++i) {
            const auto a=std::rotr(w[i-15],7)^std::rotr(w[i-15],18)^(w[i-15]>>3);
            const auto b=std::rotr(w[i-2],17)^std::rotr(w[i-2],19)^(w[i-2]>>10);
            w[i] = w[i-16]+a+w[i-7]+b;
        }
        auto a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],j=h[7];
        for (std::size_t i=0; i<64; ++i) {
            const auto s1=std::rotr(e,6)^std::rotr(e,11)^std::rotr(e,25);
            const auto t1=j+s1+((e&f)^(~e&g))+k[i]+w[i];
            const auto s0=std::rotr(a,2)^std::rotr(a,13)^std::rotr(a,22);
            const auto t2=s0+((a&b)^(a&c)^(b&c));
            j=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=j;
    }
public:
    void append(const unsigned char* data, std::size_t count) {
        bytes += count;
        while (count) {
            const auto take=std::min(count, block.size()-used);
            std::copy_n(data,take,block.data()+used);data+=take;count-=take;used+=take;
            if (used==block.size()) { transform(); used=0; }
        }
    }
    std::string finish() {
        const auto bits=bytes*8;
        block[used++]=0x80;
        if (used>56) { std::fill(block.begin()+used,block.end(),0);transform();used=0; }
        std::fill(block.begin()+used,block.begin()+56,0);
        for (std::size_t i=0;i<8;++i)block[63-i]=static_cast<unsigned char>(bits>>(8*i));
        transform();std::ostringstream output;output<<std::hex<<std::setfill('0');
        for(auto value:h)output<<std::setw(8)<<value;
        return output.str();
    }
};
}

std::string audioFingerprint(const fs::path& path, std::atomic_bool& cancel, bool cooperative) {
    require(fs::symlink_status(path).type() == fs::file_type::regular, "Only regular files can be compared");
    std::ifstream input(path, std::ios::binary);
    require(bool(input), "Cannot open file to compare it");
    Sha256 digest;
    std::array<unsigned char, 65536> buffer{};
    while (input) {
        if (cooperative) backgroundCheckpoint(cancel);
        else require(!cancel, "Cancelled");
        input.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
        if (const auto count = input.gcount(); count > 0) digest.append(buffer.data(), static_cast<std::size_t>(count));
    }
    require(input.eof() && !input.bad(), "Cannot read file to compare it");
    return digest.finish();
}
std::string bytesFingerprint(std::span<const std::uint8_t> bytes) {
    Sha256 digest;
    digest.append(bytes.data(), bytes.size());
    return digest.finish();
}

void writeFailed(const fs::path& path) {
    std::error_code error;
    const auto space = fs::space(path.parent_path(), error);
    if (!error && space.available < 32ULL * 1024 * 1024) throw RetryableError(WorkFailure::space, "Not enough free space");
    throw RetryableError(WorkFailure::io, "Cannot write to storage");
}

OutputFile::OutputFile(fs::path target) : path(std::move(target)) {
#ifdef _WIN32
    file = _wfopen(path.c_str(), L"wb");
#else
    file = std::fopen(path.c_str(), "wb");
#endif
    if (!file) writeFailed(path);
}
OutputFile::~OutputFile() { if (file) std::fclose(file); }
void OutputFile::write(const void* data, std::size_t size) {
    if (size && std::fwrite(data, 1, size, file) != size) writeFailed(path);
}
void OutputFile::finish() {
    bool ok = std::fflush(file) == 0;
#ifndef _WIN32
    ok = ok && ::fsync(::fileno(file)) == 0;
#endif
    ok = std::fclose(std::exchange(file, nullptr)) == 0 && ok;
    if (!ok) writeFailed(path);
#ifdef _WIN32
    storage::syncFile(path);
#endif
}

Temporary::Temporary(fs::path target) : destination(std::move(target)), temporary(destination) {
    temporary += ".qmc-tmp";
    // Left by a version or a process that never finished. Removing a link
    // removes the link, not what it points to.
    std::error_code ignored;
    fs::remove(temporary, ignored);
}
Temporary::~Temporary() { std::error_code ignored; fs::remove(temporary, ignored); }
void Temporary::write(const void* data, std::size_t size) {
    OutputFile out(temporary);
    out.write(data, size);
    out.finish();
}
void Temporary::commit(std::atomic_bool& cancel, const std::function<void()>& unchanged) {
    {
        const auto lease = holdAudioWrite(cancel);
        if (unchanged) unchanged();
        storage::replace(temporary, destination);
    }
    // Never make the game wait for storage while the lease is held.
    storage::syncDirectory(destination.parent_path());
}
void replaceFile(const fs::path& destination, const void* data, std::size_t size, std::atomic_bool& cancel,
                 const std::function<void()>& unchanged) {
    Temporary temporary(destination);
    temporary.write(data, size);
    QMC_CHECKPOINT("map_write");
    temporary.commit(cancel, unchanged);
    QMC_CHECKPOINT("map_written");
}
void replaceFileNow(const fs::path& destination, const void* data, std::size_t size) {
    Temporary temporary(destination);
    temporary.write(data, size);
    QMC_CHECKPOINT("map_write");
    storage::replace(temporary.path(), destination);
    storage::syncDirectory(destination.parent_path());
}

bool isLeftover(std::string_view name) {
    return name.ends_with(".qmc-tmp") || name.ends_with(".qmc-new.tmp") || name.ends_with(".qmc-txn.json") ||
           name == ".qmc-restore.json" || name.starts_with(".qmc-restore-") ||
           (name.starts_with(".qmc-write-") && name.ends_with(".tmp"));
}
std::size_t removeLeftovers(const fs::path& directory) {
    std::vector<fs::path> found;
    for (const auto& entry : fs::directory_iterator(directory))
        if (isLeftover(entry.path().filename().string()) && (entry.is_symlink() || !entry.is_directory())) found.push_back(entry.path());
    for (const auto& path : found) fs::remove(path);
    return found.size();
}
nlohmann::json cleanupLibraryArtifacts(const std::vector<fs::path>& roots, std::atomic_bool& stop) {
    auto errors = nlohmann::json::array();
    const auto clean = [&](const fs::path& directory) {
        try { removeLeftovers(directory); }
        catch (const std::exception& error) { errors.push_back({{"path", directory.string()}, {"error", error.what()}}); }
    };
    for (const auto& root : roots) {
        std::error_code error;
        // A library that is gone has nothing left to clean.
        if (!fs::is_directory(root, error)) continue;
        clean(root);
        try {
            for (const auto& entry : fs::directory_iterator(root)) {
                if (stop) return errors;
                if (entry.is_directory() && !entry.is_symlink()) clean(entry.path());
            }
        } catch (const std::exception& failure) { errors.push_back({{"path", root.string()}, {"error", failure.what()}}); }
    }
    return errors;
}

#ifdef QMC_CRASH_TESTING
namespace test {
namespace { CrashCheckpoint hook; }
void setCrashCheckpoint(CrashCheckpoint value) { hook = std::move(value); }
void crashCheckpoint(std::string_view phase) { if (hook) hook(phase); }
}
#endif
}
