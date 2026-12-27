#include "storage.hpp"
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <mutex>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
std::string read(const fs::path& path) {
#ifdef _WIN32
    // Share deletion so the test observes atomic rename instead of preventing
    // it with a Windows stream handle that denies replacement.
    auto handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    check(handle != INVALID_HANDLE_VALUE, "Cannot open storage test JSON");
    struct Close { HANDLE value; ~Close() { CloseHandle(value); } } close{handle};
    std::string result;
    char block[4096]; DWORD count = 0;
    do {
        check(ReadFile(handle, block, sizeof(block), &count, nullptr), "Cannot read storage test JSON");
        result.append(block, count);
    } while (count);
    return result;
#else
    std::ifstream in(path, std::ios::binary);
    check(bool(in), "Cannot open storage test JSON");
    return {std::istreambuf_iterator<char>(in), {}};
#endif
}
void text(const fs::path& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary); out << value; out.close();
    check(bool(out), "Cannot write storage test fixture");
}
template<typename F> bool rejected(F work) { try { work(); return false; } catch (const std::exception&) { return true; } }
struct Folder {
    fs::path path = fs::temp_directory_path() / ("qmc-storage-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Folder() { fs::create_directory(path); }
    ~Folder() { std::error_code error; fs::remove_all(path, error); }
};
}

int main() {
    try {
        Folder folder;
        const auto destination = folder.path / "state.json";
        qmc::storage::writeJson(destination, { {"state", "old"} });
        // Exercise a brand-new replacement destination separately from JSON's
        // first write. Both paths must recognize native ENOENT as absence.
        const auto freshDestination = folder.path / "fresh-destination.json";
        const auto freshCandidate = folder.path / "fresh-candidate.tmp";
        text(freshCandidate, "complete new file");
        qmc::storage::syncFile(freshCandidate);
        qmc::storage::replace(freshCandidate, freshDestination);
        check(read(freshDestination) == "complete new file" && !fs::exists(freshCandidate),
              "A missing atomic-replacement destination was treated as an error");
        const auto old = read(destination);
        const Json invalidUtf8 = { {"state", std::string(1, static_cast<char>(0xff))} };
        bool failure = false;
        try { qmc::storage::writeJson(destination, invalidUtf8); }
        catch (const qmc::storage::WriteError& error) { failure = !error.committed(); }
        check(failure && read(destination) == old, "Failed JSON serialization changed the committed state");
        for (const auto& entry : fs::directory_iterator(folder.path))
            check(!entry.path().filename().string().starts_with(".qmc-write-"), "JSON failure leaked an owned temporary");

        const auto second = folder.path / "second"; fs::create_directory(second);
        const auto foreignTemporary = second / "prepared.tmp"; text(foreignTemporary, "foreign");
        check(rejected([&] { qmc::storage::replace(foreignTemporary, destination); }) &&
              read(destination) == old && read(foreignTemporary) == "foreign",
              "Cross-directory replacement was accepted or damaged existing data");
        const auto alias = folder.path / "alias.tmp";
        std::error_code hardLinkError;
        fs::create_hard_link(destination, alias, hardLinkError);
        if (!hardLinkError) {
            check(rejected([&] { qmc::storage::replace(alias, destination); }) && read(destination) == old,
                  "A hard-link alias was accepted as a replacement candidate");
            fs::remove(alias);
        }
        check(rejected([&] { qmc::storage::replace(folder.path / "missing.tmp", destination); }) && read(destination) == old,
              "A missing temporary damaged existing data");

        const auto directoryDestination = folder.path / "directory.json"; fs::create_directory(directoryDestination);
        text(directoryDestination / "keep", "untouched");
        check(rejected([&] { qmc::storage::writeJson(directoryDestination, { {"state", "new"} }); }) &&
              read(directoryDestination / "keep") == "untouched", "JSON writing replaced a directory");

        const auto link = folder.path / "linked.json";
        std::error_code linkError; fs::create_symlink(destination, link, linkError);
        if (!linkError) {
            check(rejected([&] { qmc::storage::writeJson(link, { {"state", "new"} }); }) && read(destination) == old && fs::is_symlink(link),
                  "JSON writing followed or replaced a destination symlink");
            check(rejected([&] { qmc::storage::replace(link, destination); }) && read(destination) == old,
                  "Atomic replacement followed a source symlink");
            fs::remove(link);
            fs::create_symlink(folder.path / "nonexistent-target", link, linkError);
            if (!linkError) {
                check(rejected([&] { qmc::storage::writeJson(link, { {"state", "new"} }); }) && fs::is_symlink(link),
                      "A dangling destination symlink was mistaken for an absent file");
                fs::remove(link);
            }
        }
        const auto candidate = folder.path / "candidate.tmp"; text(candidate, "new bytes");
        qmc::storage::syncFile(candidate);
        qmc::storage::replace(candidate, destination);
        const auto directorySync = qmc::storage::syncDirectory(folder.path);
        check(read(destination) == "new bytes" && !fs::exists(candidate), "Synced replacement did not commit exact bytes");
        check(rejected([&] { qmc::storage::syncDirectory(destination); }), "A regular file was accepted for directory sync");

        // Every reader must observe a complete old or new document while
        // independent writers create their own exclusive sibling temporaries.
        const std::string payload(4096, 'z');
        qmc::storage::writeJson(destination, { {"writer", 0}, {"sequence", 0}, {"payload", payload} });
        std::atomic_bool stop{false};
        std::mutex errorMutex;
        std::exception_ptr error;
        auto remember = [&] { std::lock_guard lock(errorMutex); if (!error) error = std::current_exception(); stop = true; };
        std::thread reader([&] {
            try {
                while (!stop) {
                    const auto value = Json::parse(read(destination));
                    check(value.at("payload") == payload && value.at("sequence").get<int>() >= 0,
                          "Atomic JSON reader observed an incomplete document");
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            } catch (...) { remember(); }
        });
        std::vector<std::thread> writers;
        for (int index = 1; index <= 3; ++index) writers.emplace_back([&, index] {
            try {
                for (int sequence = 0; sequence < 10 && !stop; ++sequence)
                    qmc::storage::writeJson(destination, { {"writer", index}, {"sequence", sequence}, {"payload", payload} });
            } catch (...) { remember(); }
        });
        for (auto& writer : writers) writer.join();
        stop = true; reader.join();
        if (error) std::rethrow_exception(error);
        for (const auto& entry : fs::directory_iterator(folder.path))
            check(!entry.path().filename().string().starts_with(".qmc-write-"), "Completed JSON writes leaked temporaries");
        std::cout << "Storage tests passed: failure preservation, sibling/alias checks, symlink rejection, exact rename, concurrent JSON readers/writers; directory_sync_supported="
                  << directorySync << '\n';
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
