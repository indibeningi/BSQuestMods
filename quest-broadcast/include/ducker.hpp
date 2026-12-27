#pragma once
// Lowers the game while you speak and brings it back when you stop. Only in the stream.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace broadcast {

class Ducker {
    static constexpr float quietest = 0.012f; // Below this it is never a voice (about -38 dB).
    static constexpr float above = 3;         // Times over the background noise.
    static constexpr float confirm = 0.04f;   // Seconds of voice: a knock on the controller does not count.
    static constexpr float hold = 0.7f;       // Seconds it waits after the last word, so it does not pump between words.
    static constexpr float down = 0.08f, up = 0.45f; // Seconds: fast when lowering, gradual when coming back.
    float noise_ = quietest / above, heard_ = 0, held_ = 0, gain_ = 1;

public:
    float gain() const { return gain_; }

    // `level`: average loudness (RMS) of the microphone. `lowered`: volume of the game while you speak; 1 turns it off.
    float update(float level, float seconds, float lowered) {
        const bool voice = level > std::max(quietest, noise_ * above);
        // The background drops at once and rises slowly: the gaps between syllables keep it low while you speak,
        // and steady noise, such as music leaking in from the speakers, ends up being background.
        noise_ += (level - noise_) * (1 - std::exp(-seconds / (level < noise_ ? 0.2f : 15.f)));
        heard_ = voice ? heard_ + seconds : std::max(0.f, heard_ - seconds);
        heard_ = std::min(heard_, 2 * confirm);
        if (voice && heard_ >= confirm) held_ = hold;
        else held_ = std::max(0.f, held_ - seconds);
        const float target = held_ > 0 ? lowered : 1;
        gain_ += (target - gain_) * (1 - std::exp(-seconds / (target < gain_ ? down : up)));
        return gain_;
    }

    // Adds the microphone to the game, both in stereo and of the same length, lowering the game underneath.
    void mix(std::span<std::int16_t> game, std::span<const std::int16_t> voice, float seconds, float lowered) {
        const auto count = std::min(game.size(), voice.size()) / 2;
        if (count == 0) return;
        float energy = 0;
        for (std::size_t i = 0; i < count; ++i) { const float sample = static_cast<float>(voice[2 * i]) / 32768; energy += sample * sample; }
        const float before = gain_, change = update(std::sqrt(energy / static_cast<float>(count)), seconds, lowered) - before;
        for (std::size_t i = 0; i < count; ++i) {
            const float gain = before + change * static_cast<float>(i + 1) / static_cast<float>(count); // Without steps, which would click.
            for (std::size_t at = 2 * i; at < 2 * i + 2; ++at)
                game[at] = static_cast<std::int16_t>(std::clamp(static_cast<float>(game[at]) * gain + static_cast<float>(voice[at]), -32768.f, 32767.f));
        }
    }
};

}
