#include "Utils/Sha1Neon.hpp"
#include "Utils/SelectionWork.hpp"
#include <iostream>
#include <stdexcept>
#include <filesystem>
#include <fstream>
#include <unistd.h>
using SongCore::Utils::SHA1_NEON;
void verify(const std::string& text, const std::string& expected) {
    for (size_t chunk : {size_t(1), size_t(63), size_t(64), size_t(65), size_t(65536)}) {
        SHA1_NEON hash;
        for (size_t pos = 0; pos < text.size(); pos += chunk)
            hash.update(reinterpret_cast<const uint8_t*>(text.data() + pos), std::min(chunk, text.size() - pos));
        if (hash.finalize() != expected) throw std::runtime_error("SIMD SHA1 golden vector or chunk boundary mismatch");
    }
}
int main() {
    try {
        verify("", "DA39A3EE5E6B4B0D3255BFEF95601890AFD80709");
        verify("abc", "A9993E364706816ABA3E25717850C26C9CD0D89D");
        verify("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "84983E441C3BD26EBAAE4AA1F95129E5E54670F1");
        verify(std::string(1000000, 'a'), "34AA973CD4C4DAA4F61EEB2BDBAD27316534016F");
        std::cout << "SIMD SHA1: four golden vectors and five streaming boundaries passed\n";
        auto path = std::filesystem::path("/data/local/tmp") / ("songcore-neon-" + std::to_string(::getpid()) + ".bin");
        struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code error; std::filesystem::remove(path, error); } } cleanup{path};
        auto write = [&](const std::string& text) {
            std::ofstream file(path, std::ios::binary | std::ios::trunc);
            file.write(text.data(), text.size());
            if (!file) throw std::runtime_error("Cannot write SHA1 test fixture");
        };
        SHA1_NEON reference, fromFiles;
        for (size_t size : {size_t(0), size_t(3), size_t(65536), size_t(65537), size_t(200003)}) {
            std::string data(size, 'a');
            write(data);
            reference.update(data);
            if (!fromFiles.updateFile(path)) throw std::runtime_error("SHA1 file reader rejected a valid fixture");
        }
        if (reference.finalize() != fromFiles.finalize()) throw std::runtime_error("SHA1 file concatenation differs from direct updates");
        write(std::string(262144, 'a'));
        unsigned checks = 0;
        bool cancelled = false;
        try {
            SongCore::Utils::SelectionWorkScope scope([&] { return ++checks == 2; });
            SHA1_NEON hash;
            hash.updateFile(path);
        } catch (const SongCore::Utils::SelectionCancelled&) { cancelled = true; }
        if (!cancelled || checks != 2) throw std::runtime_error("SHA1 file cancellation did not interrupt between blocks");
        std::cout << "SIMD SHA1: empty/exact/partial/multiple file chunks, concatenation and cancellation passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
