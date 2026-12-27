#pragma once
// The chat at work: a thread asks YouTube, draws each message, has it read aloud
// and handles map requests. The main thread only picks up finished images.
#include "cards.hpp"
#include "settings.hpp"
#include <string>
#include <vector>

namespace broadcast::feed {

struct Config {
    ChatSettings chat;
    SpeechSettings speech;
    RequestSettings requests;
    std::string video; // The YouTube account knows it; with server and key it is looked up by channel.
    bool playing = false;
    bool canRenew = false; // Streaming to YouTube with a key.
};
struct Change {
    enum class Type { Add, Remove, RemoveAuthor, Clear } type;
    std::string id, authorId;
    paint::Bitmap image;
};

// Main thread.
void configure(Config config);
void start();
void stop();
void sample(); // Sample messages, to place the panel without streaming.
std::vector<Change> take();
cards::Header header();
enum class Missing { No, Never, Ended };
Missing missing(); // Data is being sent, but there is no stream on the channel: it never appeared, or it has ended.
bool takeRenew(); // true once, if it is worth reconnecting so that YouTube opens the broadcast.

void notice(const std::string& text); // A notice from the mod inside the chat. From any thread.

}
