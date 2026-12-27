#include "LegacyMigration.hpp"
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace PlaylistCore::Legacy;
void check(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
void put(const fs::path& p, const char* text) { std::ofstream(p) << text; }
std::string get(const fs::path& p) { std::ifstream f(p); return std::string(std::istreambuf_iterator<char>(f), {}); }
int main() {
    auto root = fs::temp_directory_path() / ("playlist-migration-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    struct Cleanup { fs::path p; ~Cleanup() { std::error_code e; fs::remove_all(p,e); } } cleanup{root};
    try {
        int reports=0;
        auto report=[&](const auto&, const auto&) { ++reports; };
        auto missing=Scan(root/"missing",report);
        check(missing.files.empty() && !reports,"missing directory should be a harmless empty scan");
        put(root/"ordinary.bplist","unchanged");
        auto stamp=fs::last_write_time(root/"ordinary.bplist");
        auto ordinary=Scan(root,report);
        check(ordinary.files.size()==1 && !ordinary.migrated && !ordinary.issues,"ordinary names must not migrate");
        check(fs::last_write_time(root/"ordinary.bplist")==stamp && get(root/"ordinary.bplist")=="unchanged","ordinary file changed");
        put(root/"late.bplist_BMBF.json_BMBF.json","late import");
        auto late=Scan(root,report);
        check(late.migrated==1 && late.files.size()==2 && get(root/"late.bplist")=="late import","late or repeated-suffix import lost");
        put(root/"ordinary.bplist_BMBF.json","collision");
        put(root/"_BMBF.json","empty destination");
        fs::create_directory(root/"folder.bplist_BMBF.json");
        std::error_code ec;
        fs::create_symlink(root/"ordinary.bplist",root/"link.bplist_BMBF.json",ec);
        auto colliding=Scan(root,report);
        check(colliding.migrated==0 && colliding.issues==2,"collisions and empty destinations must remain visible");
        check(get(root/"ordinary.bplist")=="unchanged" && get(root/"ordinary.bplist_BMBF.json")=="collision","collision overwrote a playlist");
        check(fs::is_directory(root/"folder.bplist_BMBF.json"),"directory renamed");
        check(colliding.files.size()==4,"directory or symlink entered playlist snapshot");
        put(root/"race-a","first"); put(root/"race-b","second");
        std::atomic<int> successes=0, ready=0;
        auto move=[&](const char* source) { ++ready; while (ready.load()!=2) std::this_thread::yield(); std::error_code error; if (RenameNoReplace(root/source,root/"winner",error)) ++successes; };
        std::thread a(move,"race-a"), b(move,"race-b"); a.join(); b.join();
        check(successes==1,"racing imports must have exactly one winner");
        check(fs::exists(root/"race-a") != fs::exists(root/"race-b"),"losing racing source was removed");
        auto winner=get(root/"winner"); check(winner=="first" || winner=="second","racing destination corrupted");
        check(MigratedName(".._BMBF.json").empty(),"parent traversal destination accepted");
        std::cout << "No-op, late imports, suffix chains, missing directory, collisions, symlinks and atomic races passed\n";
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
