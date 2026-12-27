#pragma once
namespace broadcast::menu {
void initialize();
void tick();
void forget(); // The game destroyed the interface.
bool previewVisible(); // A page with a preview is in sight.
}
