#include "../common/update_policy.hpp"
#include <cstdio>
#include <cstdlib>

#define CHECK(condition) \
    do { if (!(condition)) { std::printf("FAILED line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

int main() {
    using namespace bsqm::policy;
    CHECK(compareVersions("1.2.0", "1.10.0") < 0);
    CHECK(compareVersions("0.11.0-dev.9", "0.11.0-dev.11") < 0);
    CHECK(compareVersions("0.11.0-dev.11", "0.11.0") < 0);
    CHECK(compareVersions("1.0", "1.0.0") == 0);
    CHECK(compareVersions("1.0.0+build.2", "1.0.0") == 0);
    CHECK(compareVersions("2.0.0", "1.99.99") > 0);

    const auto releases = parseManifest(
        "# comment\r\n"
        "alpha 1.40.8 1.1.0\r\n"
        "alpha 1.40.8 1.2.0\n"
        "alpha 1.45.3 9.0.0\n"
        "beta 1.40.8 <color=red>\n"
        "beta 1.40.8 2.0.0 extra\n"
        "BETA 1.40.8 3.0.0\n"
        "gamma 1.40.8 0.5.0\n");
    CHECK(releases.size() == 4);
    CHECK(parseManifest(std::string(maximumManifestBytes + 1, 'a')).empty());
    CHECK(parseManifest("<html>404: Not Found</html>").empty());

    const std::vector<Installed> mods{{"alpha", "Alpha", "1.0.0", "1.40.8"}, {"beta", "Beta", "1.0.0", "1.40.8"},
                                      {"gamma", "Gamma", "0.5.0", "1.40.8"}};
    State state;
    auto updates = pending(mods, releases, state, "2026-12-22");
    CHECK(updates.size() == 1 && updates[0].id == "alpha" && updates[0].latest == "1.2.0");

    // OK: quiet for the rest of the day, back the next one.
    state.acknowledged = "2026-12-22";
    CHECK(pending(mods, releases, state, "2026-12-22").empty());
    CHECK(pending(mods, releases, state, "2026-12-23").size() == 1);
    // A clock moved backwards never hides the notice for good.
    CHECK(pending(mods, releases, state, "2026-12-21").size() == 1);

    // Silenced version stays quiet; a newer one speaks again.
    state = {};
    state.skipped["alpha"] = "1.2.0";
    CHECK(pending(mods, releases, state, "2027-01-01").empty());
    auto newer = releases;
    newer.push_back({"alpha", "1.40.8", "1.3.0"});
    CHECK(pending(mods, newer, state, "2027-01-01").size() == 1);

    state.acknowledged = "2027-01-01";
    const auto restored = parseState(serialize(state));
    CHECK(restored.acknowledged == state.acknowledged && restored.skipped == state.skipped);
    CHECK(parseState("garbage\nskip ../x 1.0\n").skipped.empty());

    const auto registry = parseRegistry("alpha\tAlpha Mod\t1.0.0\t1.40.8\nbroken line\n");
    CHECK(registry.size() == 1 && registry[0].name == "Alpha Mod");
    std::puts("update policy tests passed");
}
