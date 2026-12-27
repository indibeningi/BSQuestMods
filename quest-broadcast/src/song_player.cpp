#include "song_player.hpp"
#include "log.hpp"
#include "request_service.hpp"
#include "metacore/shared/songs.hpp"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <dlfcn.h>

namespace broadcast::songs {
namespace {

using Clock = std::chrono::steady_clock;

std::string pending, pendingKey, note_;
bool keep_ = false;
Clock::time_point asked;
unsigned version_ = 1;

void say(std::string text) { note_ = std::move(text); ++version_; }

// SongCore is not a dependency: without it there are no custom maps, but streaming works.
template <class Function>
Function* find(const char* name) {
    static void* library = dlopen("libsongcore.so", RTLD_NOLOAD | RTLD_NOW);
    return reinterpret_cast<Function*>(library ? dlsym(library, name) : nullptr);
}

bool select() {
    std::string id = pending;
    for (auto& c : id) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    auto* level = MetaCore::Songs::FindLevel("custom_level_" + id);
    if (!level) return false;
    // In "All songs" the game does not pick it: it has to be told which list it is in.
    const auto pack = find<GlobalNamespace::BeatmapLevelPack*()>("_ZN8SongCore3API7Loading18GetCustomLevelPackEv");
    MetaCore::Songs::SelectLevel(level, pack ? pack() : nullptr);
    if (!keep_) requests::ignore(pendingKey); // Handled.
    pending.clear();
    say("");
    return true;
}

struct Future { void* state; ~Future() {} }; // An unused std::shared_future: let it live.

}

void play(const std::string& hash, const std::string& key, bool keep) {
    pending = hash;
    pendingKey = key;
    keep_ = keep;
    if (select()) return;
    const auto refresh = find<Future(bool)>("_ZN8SongCore3API7Loading12RefreshSongsEb");
    if (!refresh) { pending.clear(); return say("SongCore is needed to load new maps"); }
    refresh(false); // Only what has changed.
    asked = Clock::now();
    say("Loading the map...");
}

void tick() {
    if (pending.empty()) return;
    const auto waited = Clock::now() - asked;
    if (waited < std::chrono::milliseconds(500)) return;
    const auto refreshing = find<bool()>("_ZN8SongCore3API7Loading18AreSongsRefreshingEv");
    if (refreshing && refreshing() && waited < std::chrono::seconds(90)) return;
    if (select() || waited < std::chrono::seconds(5)) return;
    LOG_ERROR("SongCore cannot find map %s", pendingKey.c_str());
    pending.clear();
    say("The game did not load that map. It may be damaged");
}

std::string note() { return note_; }
unsigned version() { return version_; }

}
