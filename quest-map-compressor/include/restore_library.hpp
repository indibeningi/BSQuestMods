#pragma once
#include "virtual_library.hpp"

// Leaves a library as it was before this mod, so that it works without it.
namespace qmc {
struct RestoreOptions {
    unsigned workers = 4;
    std::uintmax_t reserveBytes = 128ULL * 1024 * 1024;  // always left free
    ProgressBoard* board = nullptr;
    virtualmap::CrashGuard* guard = nullptr;
    // Injectable for deterministic disk-full tests. Production uses fs::space.
    std::function<std::uintmax_t(const fs::path&)> availableSpace;
};
// What restoring involves, before anything is touched.
struct RestorePlan {
    std::vector<BoardItem> items;  // only maps with something to undo
    std::size_t songs = 0;         // to download
    std::uintmax_t downloadBytes = 0;
    std::int64_t neededBytes = 0;  // extra space used once restored (estimate)
};
RestorePlan planRestore(const std::vector<fs::path>& folders, virtualmap::CrashGuard* guard, std::atomic_bool& cancel,
                        const Progress& progress = {});
// Each map on its own: its data is expanded, its original song and cover are
// downloaded into memory, checked and renamed into place. Safe to stop and run
// again; what is restored is not looked up twice. A compressed song BeatSaver no
// longer has becomes ordinary Vorbis, which every game reads.
//
// The report says `safe_to_uninstall` only when no map needs this mod any more;
// `needs_mod` counts the ones that do.
nlohmann::json restoreLibraries(const std::vector<fs::path>& roots, const RestoreOptions& options, const virtualmap::Fetch& fetch,
                                std::atomic_bool& cancel, const Progress& progress = {});
}
