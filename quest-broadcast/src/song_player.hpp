#pragma once
// Takes you to a downloaded map. Only if needed, and because you pressed it, it reloads the library.
#include <string>

namespace broadcast::songs {
void play(const std::string& hash, const std::string& key, bool keep);
void tick();
std::string note(); // What it is doing or what failed.
unsigned version();
}
