#pragma once
// What is read aloud from each message, and fixes to the sound before hearing it.
#include "chat.hpp"
#include "settings.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace broadcast::speech {

// Without splitting a character. The voice service takes no more than 200.
inline std::string shorten(std::string text, std::size_t limit = 190) {
    if (text.size() <= limit) return text;
    while (limit > 0 && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) --limit;
    text.resize(limit);
    return text;
}

// Empty if the message must not be read.
inline std::string speakable(const chat::Message& message, const SpeechSettings& settings) {
    using chat::Kind;
    if (message.old || message.owner || message.kind == Kind::Notice) return {};
    if (settings.onlySpecial && message.kind == Kind::Text) return {};
    std::string text;
    const auto plain = message.plain();
    if (plain.starts_with("!")) return {}; // Commands for the mod or other bots.
    for (std::size_t at = 0; at < plain.size();) { // Strips links and repetitions of a letter.
        auto end = std::min(plain.find_first_of(" \n\t", at), plain.size());
        const std::string_view word = std::string_view(plain).substr(at, end - at);
        if (word.find("://") != std::string_view::npos || word.starts_with("www.")) text += "a link";
        else for (std::size_t i = 0; i < word.size(); ++i) if (i < 3 || word[i] != word[i - 1] || word[i] != word[i - 2] || word[i] != word[i - 3] || static_cast<unsigned char>(word[i]) >= 128) text += word[i];
        text += ' ';
        at = end + 1;
    }
    while (!text.empty() && text.back() == ' ') text.pop_back();
    std::string name;
    for (const char c : message.author) if (c != '@') name += c == '_' || c == '.' || c == '-' ? ' ' : c;
    // Automatic names end in a code: "maria-x3k".
    if (const auto dash = message.author.rfind('-'); dash != std::string::npos && dash > 1 && message.author.size() - dash == 4) name = name.substr(0, dash - (message.author[0] == '@'));
    if (message.kind == Kind::Paid || message.kind == Kind::Sticker) return shorten(name + " sends " + message.amount + (text.empty() ? "" : ": " + text));
    if (message.kind == Kind::Member) return shorten(name + " supports the channel" + (text.empty() ? "" : ": " + text));
    if (message.kind == Kind::Gift) return shorten(name + " " + text);
    if (text.empty()) return {}; // Emojis only.
    return shorten(settings.names ? name + " says: " + text : text);
}

struct Sound { int rate = 0; std::vector<std::int16_t> samples; }; // A channel.

// Faster or slower without changing pitch: overlaps pieces, choosing where they fit best.
inline Sound stretch(const Sound& sound, float speed) {
    const int block = sound.rate / 40, overlap = block / 3, search = overlap / 2; // 25 ms.
    const auto size = static_cast<int>(sound.samples.size());
    if (block < 60 || size < 4 * block || std::fabs(speed - 1) < 0.02f || speed <= 0) return sound;
    const auto& in = sound.samples;
    Sound out{sound.rate, std::vector<std::int16_t>(in.begin(), in.begin() + block)};
    for (int step = 1;; ++step) {
        const int ideal = static_cast<int>(static_cast<float>(step * (block - overlap)) * speed);
        if (ideal + search + block > size) break;
        const auto* tail = out.samples.data() + out.samples.size() - overlap;
        int best = std::max(0, ideal - search);
        double bestScore = -1e30;
        for (int at = best; at <= ideal + search; at += 2) {
            double score = 0, energy = 1;
            for (int i = 0; i < overlap; i += 2) { score += static_cast<double>(tail[i]) * in[at + i]; energy += static_cast<double>(in[at + i]) * in[at + i]; }
            score /= std::sqrt(energy);
            if (score > bestScore) { bestScore = score; best = at; }
        }
        for (int i = 0; i < overlap; ++i) {
            auto& sample = out.samples[out.samples.size() - overlap + i];
            sample = static_cast<std::int16_t>((sample * (overlap - i) + in[best + i] * i) / overlap);
        }
        out.samples.insert(out.samples.end(), in.begin() + best + overlap, in.begin() + best + block);
    }
    return out;
}

inline std::vector<float> resample(const Sound& sound, int rate, float gain) {
    if (sound.samples.empty() || sound.rate <= 0 || rate <= 0) return {};
    std::vector<float> out(sound.samples.size() * static_cast<std::size_t>(rate) / static_cast<std::size_t>(sound.rate));
    for (std::size_t i = 0; i < out.size(); ++i) {
        const double at = static_cast<double>(i) * sound.rate / rate;
        const auto index = static_cast<std::size_t>(at);
        const float a = sound.samples[index], b = sound.samples[std::min(index + 1, sound.samples.size() - 1)];
        out[i] = std::clamp((a + (b - a) * static_cast<float>(at - static_cast<double>(index))) / 32768 * gain, -1.f, 1.f);
    }
    return out;
}

}
