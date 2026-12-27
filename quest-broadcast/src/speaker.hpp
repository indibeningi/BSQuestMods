#pragma once
// Reads texts aloud with Google's web voice (the Translate one). It is not documented: if it
// stops working, only the reading is lost. What is sent is already public in the chat.
#include "speech.hpp"
#include "voice_ring.hpp"
#include <string>

namespace broadcast::speaker {

void say(const std::string& text, const SpeechSettings& settings); // Few are queued: old ones are skipped.
void silence();
void streamTo(VoiceRing* ring, int rate); // Main thread. With `inStream`, it also goes to the stream.
std::string problem();

}
