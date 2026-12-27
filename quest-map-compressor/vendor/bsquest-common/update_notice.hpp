#pragma once
// "Update available" notice shared by the BSQuestMods mods. It only informs:
// nothing is downloaded or installed, and every failure is silent.
namespace bsqm __attribute__((visibility("hidden"))) {
// Call once from late_load, on the Unity main thread, after BSML::Init().
// One dialog lists every registered mod, whichever of them shows it.
void registerUpdateNotice(const char* id, const char* name, const char* version, const char* game) noexcept;
}
