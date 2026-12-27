#pragma once
// Map requests at work: asks BeatSaver, downloads what you accept and saves the list.
#include "requests.hpp"
#include <memory>
#include <string>
#include <vector>

namespace broadcast::requests {

void command(const chat::Message& message, const Command& command, const RequestSettings& limits); // Chat thread.

// Main thread.
void hold(bool playing); // Nothing is downloaded in the middle of a level: it goes on afterwards.
void initialize(const std::string& folder);
std::vector<Request> list();
unsigned version(); // Changes every time the list changes.
int waiting();
void accept(const std::string& key); // Downloads the map. It does not reload the library.
void ignore(const std::string& key);
void keep(const std::string& key, bool saved);
void block(const std::string& key, bool user); // To the user or the map.
void unblockAll();
std::size_t blocked();
bool takeOpenChange(bool& open); // A moderator typed !open or !close.

}
