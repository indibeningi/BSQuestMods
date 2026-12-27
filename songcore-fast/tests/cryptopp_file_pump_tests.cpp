#include "Utils/PumpFile.hpp"
#include "libcryptopp/shared/files.h"
#include "libcryptopp/shared/sha.h"
#include "libcryptopp/shared/filters.h"
#include <sstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace CryptoPP;
using namespace SongCore::Utils;
void check(bool result, const char* message) { if (!result) throw std::runtime_error(message); }

int main() {
    try {
        auto path = std::filesystem::path("/data/local/tmp") / ("songcore-pump-" + std::to_string(::getpid()) + ".bin");
        struct Cleanup { std::filesystem::path path; ~Cleanup() { std::error_code error; std::filesystem::remove(path, error); } } cleanup{path};
        auto write = [&](const std::string& data) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(data.data(), data.size());
            check(bool(output), "Cannot write test input file");
        };
        // Reproduce the old termination bug without allowing the test to hang.
        write("abc");
        std::string oldOutput;
        FileSource oldSource(path.c_str(), false, new StringSink(oldOutput));
        lword last = 0;
        unsigned iterations = 0;
        for (; iterations < 8 && !oldSource.SourceExhausted(); ++iterations) last = oldSource.Pump(65536);
        check(iterations == 8 && last == 0 && !oldSource.SourceExhausted(), "Old EOF/message behavior did not reproduce");
        std::cout << "Reproduced: old loop still not exhausted after 8 pumps; final transfer=0\n";

        SHA1 reference, actual;
        std::string digest;
        HashFilter filter(actual, new StringSink(digest));
        for (size_t size : {size_t(0), size_t(3), size_t(65536), size_t(65537), size_t(200003)}) {
            std::string data(size, '\0');
            for (size_t i = 0; i < size; ++i) data[i] = static_cast<char>((i * 31 + size) % 251);
            reference.Update(reinterpret_cast<const byte*>(data.data()), data.size());
            write(data);
            FileSource source(path.c_str(), false);
            source.Attach(new Redirector(filter));
            PumpFileChunks(source);
            source.Detach();
            check(digest.empty(), "MessageEnd was incorrectly sent between canonical files");
            std::cout << "Pumped " << size << " bytes and returned at EOF\n";
        }
        filter.MessageEnd();
        byte expected[SHA1::DIGESTSIZE]; reference.Final(expected);
        check(digest == std::string(reinterpret_cast<const char*>(expected), sizeof(expected)), "Canonical concatenated SHA1 changed");

        std::string data(262144, 'a'), output;
        write(data);
        FileSource source(path.c_str(), false, new StringSink(output));
        bool cancelled = false;
        try {
            SelectionWorkScope scope([&] { return output.size() >= 65536; });
            PumpFileChunks(source);
        } catch (const SelectionCancelled&) { cancelled = true; }
        check(cancelled && output.size() == 65536, "Cancellation failed at the first 64 KiB boundary");
        std::cout << "Cancellation after first block and concatenated SHA1 passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
