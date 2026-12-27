#pragma once
// What the mod does, without interface: settings, account, and starting or ending the stream.
// Everything is called from the main thread.
#include "broadcaster.hpp"
#include "settings.hpp"
#include <string>

namespace broadcast::app {

struct Login {
    bool active = false;
    std::string page, code, message;
};

Settings& settings();
void save(); // After changing settings(). Video ones apply to the next stream; the rest, immediately.

void initialize();
void tick(); // About four times a second.
void menuReady(); // The main menu is visible: the countdown may start.

void start();
void stop(); // Also cancels the countdown.
bool busy();
bool live(); // The audience can already see it.
bool playing(); // In a level, also while paused.
bool paused(); // In a level, with the pause menu in front.
void setPaused(bool value);
void setPlaying(bool playing);
CameraMode cameraMode(); // The one in use now: while playing, only "What you see" unless explicitly allowed and the headset keeps up.
bool cameraTooSlow(); // It was turned off in this session because frames were dropping.
void cameraChanged(); // You chose it again: another chance.
void frame(); // Every frame, after the game has moved everything.

// If the microphone cannot be opened, `microphoneNote` says what is missing.
void muteMicrophone(bool muted);
bool microphoneOpen();
std::string microphoneNote();
void sayTest();

int countdown(); // Seconds left; -1 if there is no countdown.
Broadcaster::Status status();
std::string notice(); // A problem the user should know about, or empty.

bool ready(std::string& missing); // Is there an account or a key? If not, what is missing.
bool signedIn();
std::string destinationName();
std::string takeDropped(); // When opening the page: whatever setup.ps1 left with the game open. Empty if nothing.
std::string importFile(); // Reads the file the user left. Returns what happened.
void beginLogin();
void cancelLogin();
void signOut();
Login login();
std::string preview(const std::string& pattern, bool title);

}
