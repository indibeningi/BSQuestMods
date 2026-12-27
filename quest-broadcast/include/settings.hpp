#pragma once
// Broadcast settings. No Unity or Android: covered by the PC tests.
#include "codec.hpp"
#include <algorithm>
#include <string>
#include <string_view>

namespace broadcast {

enum class Destination { YouTube, Rtmp };
enum class Privacy { Private, Unlisted, Public };
enum class Preset { Light, Balanced, Quality, Custom };

struct VideoSettings {
    Preset preset = Preset::Balanced;
    CodecChoice codec = CodecChoice::Auto;
    // The preset sets these four, except Custom.
    int height = 720, width = 1280, fps = 30, kbps = 0; // 0: depends on codec and resolution.
    int keyframeSeconds = 2; // YouTube recommends 2 and does not accept more than 4.
    bool constantBitrate = true;
    bool realtime = true; // KEY_PRIORITY: the encoder reserves capacity so it does not fall behind.
    float fov = 70; // Vertical degrees. More than fits in 16:9 inside the eye image: on Quest 2, about 55.
    float tilt = 0; // Degrees: moves the framing up or down inside the eye image.
    float steady = 0.5f; // Removes head shake in exchange for a bit of framing.
    bool steadyLevel = true;


    void sanitize() {
        if (preset != Preset::Custom) {
            height = preset == Preset::Light ? 480 : 720;
            fps = preset == Preset::Quality ? 60 : 30;
            kbps = 0;
        }
        height = height <= 480 ? 480 : height <= 720 ? 720 : 1080;
        width = height == 480 ? 854 : height * 16 / 9;
        fps = fps >= 60 ? 60 : 30;
        if (kbps != 0) kbps = std::clamp(kbps, 500, 20000);
        keyframeSeconds = std::clamp(keyframeSeconds, 1, 4);
        fov = fov >= 20 && fov <= 70 ? fov : 70; // Also discards NaN.
        tilt = tilt >= -20 && tilt <= 20 ? tilt : 0;
        steady = steady >= 0 && steady <= 1 ? steady : 0.5f;
    }

    // Between the minimum and what YouTube recommends for each case.
    int bitrateKbps(Codec used) const {
        if (kbps != 0) return kbps;
        const bool old = used == Codec::H264, fast = fps >= 60;
        if (height <= 480) return (old ? 2500 : 1500) * (fast ? 3 : 2) / 2;
        if (height <= 720) return fast ? (old ? 8000 : 6000) : (old ? 6000 : 4000);
        return fast ? (old ? 16000 : 12000) : (old ? 12000 : 8000);
    }
};

// Who records. Headset copies what is already drawn; the other two draw the scene again.
enum class CameraMode { Headset, Smooth, Fixed };
struct CameraSettings {
    CameraMode mode = CameraMode::Headset;
    float fov = 90; // Vertical degrees, only for the mod's own cameras. 90, like Camera2 on PC.
    // Smooth: metres relative to the head. By default, a bit behind: the sabers are fully visible.
    float offsetX = 0, offsetY = 0.1f, offsetZ = -0.6f;
    // Lag behind the head, in `smoothingDelay` seconds per unit; 0: glued to it.
    float smoothing = 1; // Of the rotation.
    float moveSmoothing = 0.3f; // Of the movement: less, so it does not fall behind when you dodge.
    float tilt = 0; // Degrees: tilts the following camera upwards.
    static constexpr float smoothingDelay = 0.35f, maxSmoothing = 3;
    static constexpr float maxFov = 150; // Vertical; at 16:9 that is 163° wide. Beyond it the centre shrinks to nothing.
    bool level = true; // Level horizon even if you tilt your head.
    bool lookAtMe = false; // Both: always points at your head, wherever the camera is.
    // Fixed: metres and degrees relative to the centre of the play area.
    float x = 0.9f, y = 2.2f, z = -1.8f, pitch = 14, yaw = -14, roll = 0;
    bool inGame = true; // If frames are missing, CameraEffort draws less, with the same view.
    bool hidePanels = true; // The chat and the quick panel do not appear in the video.

    void sanitize() {
        const auto keep = [](float& value, float low, float high, float standard) { value = value >= low && value <= high ? value : standard; };
        const CameraSettings standard;
        keep(fov, 20, maxFov, standard.fov);
        keep(offsetX, -3, 3, standard.offsetX); keep(offsetY, -3, 3, standard.offsetY); keep(offsetZ, -3, 3, standard.offsetZ);
        keep(smoothing, 0, maxSmoothing, standard.smoothing);
        keep(moveSmoothing, 0, maxSmoothing, standard.moveSmoothing);
        keep(tilt, -30, 30, 0);
        keep(x, -10, 10, 0.9f); keep(y, -2, 10, 2.2f); keep(z, -10, 10, -1.8f);
        keep(pitch, -90, 90, 14); keep(yaw, -180, 180, -14); keep(roll, -180, 180, 0);
    }
};

// Place of a panel: metres, size (width) and where it faces. It only turns towards the player.
struct Place {
    float x, y, z, width;
    void sanitize(const Place& standard) {
        const bool valid = x >= -10 && x <= 10 && y >= -2 && y <= 10 && z >= -10 && z <= 15 && width >= 0.2f && width <= 8;
        if (!valid) *this = standard;
    }
};

struct ChatSettings {
    bool enabled = true, inMenu = true, inGame = true;
    std::string channel; // @name, or the stream link if it is unlisted.
    // At the bottom they end at about 2.7 m: above the menus and the notes.
    Place menu{0, 4.45f, 4.2f, 2.6f}, game{0, 5.45f, 7.5f, 4.6f};
    float height = 1.25f; // Height relative to width.
    float opacity = 0.75f, textScale = 1.4f; // At that distance, with smaller text the headset cannot resolve it well.
    bool hideCommands = true; // The ones the mod handles: what happened with them is shown instead.
    void sanitize() {
        const ChatSettings standard;
        menu.sanitize(standard.menu);
        game.sanitize(standard.game);
        height = height >= 0.25f && height <= 2 ? height : standard.height;
        opacity = opacity >= 0 && opacity <= 1 ? opacity : standard.opacity;
        textScale = textScale >= 0.6f && textScale <= 2 ? textScale : standard.textScale;
    }
};

struct VoiceSettings {
    bool openMicrophone = false; // Start every stream with the microphone open.
    float gain = 2.5f;
    float game = 1; // Volume of the game in the stream only. In the headset nothing changes.
    bool duck = true; // Lowers the game while you speak.
    float duckAmount = 0.6f; // How much: 1 silences it.
    void sanitize() {
        const VoiceSettings standard;
        gain = gain >= 0.2f && gain <= 6 ? gain : standard.gain;
        game = game >= 0 && game <= 1.5f ? game : standard.game;
        duckAmount = duckAmount >= 0 && duckAmount <= 1 ? duckAmount : standard.duckAmount;
    }
};

struct SpeechSettings {
    bool enabled = true; // The messages, which are already public, go through Google.
    bool names = true, onlySpecial = false, inGame = true;
    bool inStream = true; // Let the audience hear it too.
    float volume = 0.9f, rate = 1.15f;
    std::string language = "en";
    void sanitize() {
        volume = volume >= 0 && volume <= 1.5f ? volume : 0.9f;
        rate = rate >= 0.5f && rate <= 2 ? rate : 1.15f;
        if (language.size() < 2 || language.size() > 5) language = "en";
    }
};

struct RequestSettings {
    bool enabled = true, open = true;
    int perUser = 3, maxQueue = 30, maxMinutes = 0, minScore = 0; // 0: no limit.
    float maxNps = 0;
    Place board{0, 1.5f, 2.1f, 1.35f}; // The window opened from the chat.
    void sanitize() {
        board.sanitize(RequestSettings{}.board);
        perUser = std::clamp(perUser, 1, 20);
        maxQueue = std::clamp(maxQueue, 1, 100);
        maxMinutes = std::clamp(maxMinutes, 0, 60);
        minScore = std::clamp(minScore, 0, 95);
        maxNps = maxNps >= 0 && maxNps <= 50 ? maxNps : 0;
    }
};

struct QuickSettings {
    bool enabled = true;
    float unlockSeconds = 1;
    Place place{-1.8f, 1.1f, 1.05f, 0.55f};
    void sanitize() {
        const QuickSettings standard;
        unlockSeconds = unlockSeconds >= 0.3f && unlockSeconds <= 4 ? unlockSeconds : 1;
        place.sanitize(standard.place);
    }
};

struct Settings {
    static constexpr int current = 7;
    int version = current;
    static constexpr int maxAudioKbps = 384; // The highest YouTube mentions for AAC.
    Destination destination = Destination::YouTube;
    // By default it neither streams on its own nor publicly.
    bool autoStart = false;
    int countdownSeconds = 10;
    Privacy privacy = Privacy::Private;
    std::string title = "Beat Saber · {day} {date}";
    std::string description = "Playing Beat Saber in virtual reality, live from a Meta Quest.{break}{break}"
        "Request a song in the chat: !bsr and the map code from beatsaver.com (for example, !bsr 25f).{break}{break}"
        "Live on {day} {date}, started at {time}.{break}{break}#BeatSaber #VR #MetaQuest";
    VideoSettings video;
    int audioKbps = maxAudioKbps; // The music is what matters most, and YouTube compresses it again.
    bool adaptiveBitrate = true;
    int session = 0; // Number of the last stream, for {session}.
    CameraSettings camera;
    ChatSettings chat;
    VoiceSettings voice;
    SpeechSettings speech;
    RequestSettings requests;
    QuickSettings quick;

    void sanitize() {
        countdownSeconds = std::clamp(countdownSeconds, 0, 60);
        audioKbps = std::clamp(audioKbps, 64, maxAudioKbps);
        video.sanitize();
        camera.sanitize();
        chat.sanitize();
        voice.sanitize();
        speech.sanitize();
        requests.sanitize();
        quick.sanitize();
    }

    // What is still as it came in an earlier version moves to this version's values; what was changed is kept.
    void upgrade() {
        const Settings standard;
        const auto renew = [](auto& value, auto old, auto fresh) { if (value == old) value = fresh; };
        const auto move = [](Place& place, Place old, Place fresh) { if (place.x == old.x && place.y == old.y && place.z == old.z && place.width == old.width) place = fresh; };
        if (version < 2) {
            move(chat.menu, {0, 3.4f, 4.2f, 2.2f}, standard.chat.menu);
            move(chat.game, {0, 3.7f, 7.5f, 3.2f}, standard.chat.game);
            renew(chat.height, 0.55f, standard.chat.height);
            renew(chat.textScale, 1.f, standard.chat.textScale);
            move(quick.place, {-1.35f, 1.15f, 1.55f, 0.55f}, standard.quick.place);
            renew(camera.fov, 70.f, standard.camera.fov);
            renew(camera.offsetY, 0.f, standard.camera.offsetY);
            renew(camera.offsetZ, 0.f, standard.camera.offsetZ);
            speech.enabled = speech.inStream = true;
        }
        if (version < 3 && description == "Live from Meta Quest. Started on {date} at {time}.") description = standard.description;
        if (version < 4) {
            move(chat.menu, {0, 3.75f, 4.2f, 2.6f}, standard.chat.menu);
            move(chat.game, {0, 4.2f, 7.5f, 4.6f}, standard.chat.game);
            renew(chat.height, 0.7f, standard.chat.height);
            chat.hideCommands = true;
            audioKbps = standard.audioKbps;
        }
        if (version < 5) {
            renew(camera.fov, 80.f, standard.camera.fov);
            renew(camera.smoothing, 0.5f, standard.camera.smoothing);
            renew(camera.inGame, false, standard.camera.inGame);
        }
        if (version < 7) renew(voice.gain, 1.5f, standard.voice.gain); // The music covered the voice.
        version = current;
    }
};

// Value of status.privacyStatus in the YouTube API.
constexpr const char* apiName(Privacy privacy) {
    return privacy == Privacy::Public ? "public" : privacy == Privacy::Unlisted ? "unlisted" : "private";
}

// Empty if URL and key are usable. The message never includes the key.
inline std::string rtmpProblem(std::string_view url, std::string_view key) {
    if (!url.starts_with("rtmp://") && !url.starts_with("rtmps://")) return "The URL must start with rtmp:// or rtmps://";
    if (url.find_first_of(" \t\r\n") != std::string::npos) return "The URL contains spaces";
    if (key.empty()) return "The stream key is missing";
    if (key.find_first_of(" \t\r\n") != std::string::npos) return "The key contains spaces";
    return {};
}

// Without TLS the key travels in the clear: the interface must warn about it.
inline bool sendsKeyInClear(std::string_view url) { return url.starts_with("rtmp://"); }

}
