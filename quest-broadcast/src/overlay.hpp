#pragma once
// Panels floating in the menu and in levels: the chat and the quick panel in the corner.
#include "painter.hpp"
#include "UnityEngine/Texture2D.hpp"
#include <string>

namespace broadcast::overlay {

void tick(); // Main thread, once per frame.
void forget(); // The game destroyed the scene.
void showSample(bool shown, bool asInGame); // To place the chat from the menu.
void alarm(const std::string& text); // A few seconds in view, also while playing and with the chat hidden.
UnityEngine::Texture2D* upload(const paint::Bitmap& bitmap);

}
