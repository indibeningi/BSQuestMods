#pragma once
// The streamer's voice. The microphone is only open while it is not muted.
#include "voice_ring.hpp"
#include <string>

namespace broadcast::microphone {

enum class Permission { Granted, Missing, Undeclared }; // Undeclared: the game does not request it in its manifest.
Permission permission();
void ask(); // Shows the headset's permission prompt.

// Main thread. `rate`: that of the stream sound.
bool open(VoiceRing* ring, int rate, float gain, std::string& error);
void close();
bool isOpen();
void setGain(float gain);
float level(); // Recent volume, from 0 to 1.

}
