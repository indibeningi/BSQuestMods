#include "app.hpp"
#include "frame_guard.hpp"
#include "eye_preview.hpp"
#include "feed.hpp"
#include "game_audio.hpp"
#include "java_net.hpp"
#include "log.hpp"
#include "menu.hpp"
#include "microphone.hpp"
#include "openxr_capture.hpp"
#include "overlay.hpp"
#include "request_service.hpp"
#include "scene_camera.hpp"
#include "speaker.hpp"
#include "storage.hpp"
#include "templates.hpp"
#include "worker.hpp"
#include "GlobalNamespace/OVRPlugin.hpp"
#include "UnityEngine/Time.hpp"
#include <chrono>
#include <ctime>
#include <filesystem>
#include <sys/stat.h>

namespace broadcast::app {
namespace {

using Clock = std::chrono::steady_clock;

const std::string data = "/sdcard/ModData/com.beatgames.beatsaber/";
const std::string configuration = data + "Configs/quest-broadcast.json", folder = data + "Mods/quest-broadcast/";
// Out of reach of other apps.
const std::string secretsPath = "/data/data/com.beatgames.beatsaber/files/quest-broadcast.json";

Settings current;
std::optional<Clock::time_point> startAt;
bool automaticDone = false;
bool playing_ = false, paused_ = false, wasLive = false;
int cameraStep = 0; // Of CameraEffort. Every level starts from zero.
bool waitingPermission = false; // The headset is asking about the microphone.
std::string microphoneNote_;

VoiceRing microphoneVoice(48000, 4800), speechVoice(96000, 24000); // A tenth and half a second of margin.
Worker& disk() { static auto* instance = new Worker; return *instance; }


// The account is also used by the broadcaster thread and the sign-in thread.
std::mutex mutex;
storage::Secrets secrets;
Login loginState;
std::string notice_;
std::string video_; // Of the broadcast created with the account: its chat does not need to be looked up.
std::atomic<unsigned> loginRound{0};

// Never destroyed: its threads may still be alive when the game closes.
Broadcaster& broadcaster() { static auto* instance = new Broadcaster; return *instance; }
void onEye(const EyeImage& eye) noexcept {
    broadcaster().onEyeImage(eye);
    eye_preview::onEyeImage(eye);
}
// Without a stream or a preview nothing stays hooked into the game.
bool capturing = false;
bool capture(bool wanted) {
    if (wanted == capturing) return true;
    if (wanted) return capturing = openxr::install(onEye);
    openxr::uninstall();
    capturing = false;
    return true;
}
void onAudio(const float* samples, int count, int channels) noexcept { broadcaster().onAudio(samples, count, channels); }

void saveSecrets() { // With the mutex held.
    if (!storage::writeFile(secretsPath, storage::serialize(secrets))) LOG_ERROR("Could not save the account");
    ::chmod(secretsPath.c_str(), 0600);
}

Moment moment(const std::tm& t) { return {t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_wday, t.tm_hour, t.tm_min}; }
Moment today() {
    const auto time = std::time(nullptr);
    std::tm local{};
    localtime_r(&time, &local);
    return moment(local);
}
std::string stamp(const char* format, bool utc) {
    const auto time = std::time(nullptr);
    std::tm parts{};
    if (utc) gmtime_r(&time, &parts);
    else localtime_r(&time, &parts);
    char text[40];
    std::strftime(text, sizeof text, format, &parts);
    return text;
}

bool youtubeKey() {
    if (current.destination != Destination::Rtmp) return false;
    std::lock_guard lock(mutex);
    return secrets.url.find(".youtube.com") != std::string::npos;
}

// On the output thread, at every connection.
std::optional<rtmp::Target> resolve(const Settings& settings, const std::string& title, const std::string& description, std::string& error) {
    std::string url, key;
    if (settings.destination == Destination::Rtmp) {
        std::lock_guard lock(mutex);
        url = secrets.url;
        key = secrets.key;
    } else {
        youtube::Account account;
        { std::lock_guard lock(mutex); account = secrets.account; }
        youtube::Client client(java::http, account);
        const auto ingest = client.prepare(settings, title, description, stamp("%Y-%m-%dT%H:%M:%SZ", true));
        {
            std::lock_guard lock(mutex);
            if (secrets.account.clientId == account.clientId && !secrets.account.refreshToken.empty()) {
                secrets.account = account;
                saveSecrets();
            }
            notice_ = ingest ? client.error() : "";
            video_ = ingest ? ingest->broadcastId : "";
        }
        if (!ingest) { error = client.error(); return std::nullopt; }
        url = ingest->url;
        key = ingest->key;
    }
    error = rtmpProblem(url, key);
    if (!error.empty()) return std::nullopt;
    auto target = rtmp::parseTarget(url, key);
    if (!target) error = "The server address is not valid";
    return target;
}

}

Settings& settings() { return current; }
void save() {
    current.sanitize();
    // On another thread: the quick panel also saves in the middle of a song.
    disk().post([text = storage::serialize(current)] { if (!storage::writeFile(configuration, text)) LOG_ERROR("Could not save the settings"); }, 1);
}

void initialize() {
    const auto text = storage::readFile(configuration);
    if (text.empty()) save();
    else if (!storage::parse(text, current)) {
        // A hand-edited file with a typo is not overwritten.
        storage::writeFile(configuration + ".broken", text);
        LOG_ERROR("quest-broadcast.json is not valid: it is saved as .broken and the default values are used");
        save();
    }
    { std::lock_guard lock(mutex); storage::parse(storage::readFile(secretsPath), secrets); }
    importFile();
    std::error_code error;
    std::filesystem::create_directories(folder, error);
    requests::initialize(folder);
    disk().post([] { hardwareEncoders(); }); // So the menu already knows when it opens.
}

std::string takeDropped() {
    std::error_code error;
    return std::filesystem::exists(data + "Configs/quest-broadcast-import.json", error) ? importFile() : std::string();
}

std::string importFile() {
    for (const char* name : {"quest-broadcast-import.json", "quest-broadcast-import.txt"}) {
        const auto path = data + "Configs/" + name;
        const auto content = storage::readFile(path);
        if (content.empty()) continue;
        std::string imported;
        {
            std::lock_guard lock(mutex);
            imported = storage::import(content, secrets, current);
            if (!imported.empty()) saveSecrets();
        }
        if (imported.empty()) return std::string(name) + " does not contain a valid key or credentials";
        std::error_code error;
        std::filesystem::remove(path, error); // The key must not stay in a shared folder.
        save();
        LOG_INFO("Imported: %s", imported.c_str());
        return "Imported: " + imported;
    }
    return "There is nothing to import in ModData/com.beatgames.beatsaber/Configs";
}

bool signedIn() { std::lock_guard lock(mutex); return secrets.account.signedIn(); }

bool ready(std::string& missing) {
    std::lock_guard lock(mutex);
    if (current.destination == Destination::Rtmp) missing = rtmpProblem(secrets.url, secrets.key);
    else missing = secrets.account.signedIn() ? "" : "You need to sign in to YouTube";
    return missing.empty();
}

std::string destinationName() {
    if (current.destination == Destination::YouTube) return "YouTube (account)";
    std::lock_guard lock(mutex);
    const auto target = rtmp::parseTarget(secrets.url, secrets.key);
    return target ? target->host + (target->tls ? "" : " (not encrypted)") : "Server not configured";
}

void start() {
    startAt.reset();
    if (broadcaster().status().state != Broadcaster::State::Idle) return;
    std::string missing;
    if (!ready(missing)) { std::lock_guard lock(mutex); notice_ = missing; return; }
    { std::lock_guard lock(mutex); notice_.clear(); video_.clear(); }
    ++current.session;
    save();
    const auto when = today();
    Broadcaster::Options options;
    options.video = current.video;
    options.audioHz = audio::sampleRate();
    options.voices = {&microphoneVoice, &speechVoice};
    speaker::streamTo(&speechVoice, options.audioHz);
    options.audioKbps = current.audioKbps;
    options.adaptiveBitrate = current.adaptiveBitrate;
    options.output = std::make_shared<RtmpOutput>([settings = current, title = broadcastTitle(current.title, when, current.session),
        description = broadcastDescription(current.description, when, current.session)](std::string& error) { return resolve(settings, title, description, error); });
    options.summary = folder + "last-broadcast.txt";
    options.notes = openxr::diagnostics;
    if (!broadcaster().start(std::move(options))) return;
    if (!capture(true)) {
        broadcaster().stop();
        std::lock_guard lock(mutex);
        notice_ = "This game version does not allow capturing the image";
    }
}

void stop() {
    startAt.reset();
    broadcaster().stop();
}

bool busy() { return startAt || broadcaster().status().state != Broadcaster::State::Idle; }
Broadcaster::Status status() { return broadcaster().status(); }
int countdown() {
    if (!startAt) return -1;
    return std::max(0, static_cast<int>(std::chrono::ceil<std::chrono::seconds>(*startAt - Clock::now()).count()));
}
std::string notice() { std::lock_guard lock(mutex); return notice_; }

void menuReady() {
    if (automaticDone) return;
    automaticDone = true; // Once per game launch: if you stop it, it does not come back on its own.
    if (current.autoStart && !busy()) startAt = Clock::now() + std::chrono::seconds(current.countdownSeconds);
}

bool live() {
    const auto state = broadcaster().status().state;
    return state == Broadcaster::State::Live || state == Broadcaster::State::Reconnecting;
}
bool playing() { return playing_; }
bool paused() { return playing_ && paused_; }
void setPaused(bool value) { paused_ = value; }
void setPlaying(bool value) { playing_ = value; paused_ = false; cameraStep = 0; requests::hold(value); }
CameraMode cameraMode() { return playing_ && !current.camera.inGame ? CameraMode::Headset : current.camera.mode; }
bool cameraLighter() { return cameraStep > 0; }
void cameraChanged() { cameraStep = 0; }

// The game comes first: if the headset loses frames, the mod's camera draws less. It keeps the view: the other one is much more closed.
static void guardFrames() {
    static FrameGuard guard;
    if (!playing_ || paused_ || !live() || cameraMode() == CameraMode::Headset || cameraStep >= CameraEffort::lightest) return guard.reset();
    if (!guard.slow(UnityEngine::Time::get_unscaledDeltaTime(), GlobalNamespace::OVRPlugin::get_systemDisplayFrequency())) return;
    guard.reset();
    cameraStep = CameraEffort::lighter(cameraStep, current.video.fps);
    const auto effort = CameraEffort::of(cameraStep, current.video.fps);
    LOG_INFO("Frames are missing: the mod's camera goes down to %d fps, %.0f %% size and %d samples until the level ends", effort.fps, effort.scale * 100, effort.samples);
}

void muteMicrophone(bool muted) {
    microphoneNote_.clear();
    waitingPermission = false;
    if (muted) return microphone::close();
    using microphone::Permission;
    const auto permission = microphone::permission();
    if (permission == Permission::Granted) microphone::open(&microphoneVoice, audio::sampleRate(), current.voice.gain, microphoneNote_);
    else if (permission == Permission::Missing) {
        waitingPermission = true;
        microphoneNote_ = "Accept the microphone permission in the headset";
        microphone::ask();
    } else microphoneNote_ = "Permission missing: in MBF, enable \"Microphone Access\" and patch again";
    if (!microphoneNote_.empty()) feed::notice(microphoneNote_);
}
bool microphoneOpen() { return microphone::isOpen(); }
std::string microphoneNote() { return microphoneNote_; }

void sayTest() { speaker::say("This is how chat messages will be read", current.speech); }

// If the stream ends without you asking, the reason stays in the status: it is cleared when you end it.
static void watchEnd() {
    static bool running = false;
    const auto status = broadcaster().status();
    const bool idle = status.state == Broadcaster::State::Idle;
    if (running && idle && !status.message.empty()) overlay::alarm("The stream has stopped. " + status.message);
    running = !idle;
    static auto missing = feed::Missing::No;
    if (const auto seen = feed::missing(); seen != missing) {
        missing = seen;
        if (!current.chat.enabled && seen != feed::Missing::No)
            overlay::alarm(seen == feed::Missing::Ended ? "Your stream has ended on YouTube, but the headset is still sending." : "Nobody is watching you: there is no public stream on your channel.");
    }
}

static void followLive() {
    const bool now = live();
    if (now != wasLive) {
        wasLive = now;
        if (now && current.voice.openMicrophone) muteMicrophone(false);
        if (!now) { muteMicrophone(true); feed::stop(); }
    }
    broadcaster().frame(current.video);
    broadcaster().useScene(cameraMode() != CameraMode::Headset);
    broadcaster().gameVolume(current.voice.game, current.voice.duck ? 1 - current.voice.duckAmount : 1);
    microphone::setGain(current.voice.gain);
    if (waitingPermission && microphone::permission() == microphone::Permission::Granted) muteMicrophone(false);
    if (bool open = false; requests::takeOpenChange(open) && open != current.requests.open) { current.requests.open = open; save(); }
    std::string video;
    { std::lock_guard lock(mutex); video = video_; }
    feed::configure({current.chat, current.speech, current.requests, video, playing_, youtubeKey()});
    if (feed::takeRenew()) broadcaster().renew();
    // With a key the channel must still be watched even if you do not want the chat.
    const bool useful = current.chat.enabled || current.speech.enabled || current.requests.enabled || youtubeKey();
    if (now) useful ? feed::start() : feed::stop();
}

void frame() {
    guardFrames();
    const bool shown = menu::previewVisible(), headset = cameraMode() == CameraMode::Headset;
    auto camera = current.camera;
    camera.mode = cameraMode();
    scene_camera::tick(camera, current.video, CameraEffort::of(cameraStep, current.video.fps), live(), shown, onEye);
    eye_preview::tick(shown && headset && !playing_, current.video);
    overlay::tick();
}

void tick() {
    if (startAt && Clock::now() >= *startAt) start();
    followLive();
    watchEnd();
    static bool blocked = false; // If the game does not allow it, do not insist four times a second.
    const bool wanted = broadcaster().status().state != Broadcaster::State::Idle || eye_preview::active();
    if (!wanted) blocked = false;
    if (!blocked) blocked = !capture(wanted);
    if (broadcaster().status().state == Broadcaster::State::Idle) audio::release();
    else audio::follow(onAudio);
}

std::string preview(const std::string& pattern, bool title) {
    return title ? broadcastTitle(pattern, today(), current.session + 1) : broadcastDescription(pattern, today(), current.session + 1);
}

Login login() { std::lock_guard lock(mutex); return loginState; }
void cancelLogin() {
    ++loginRound;
    std::lock_guard lock(mutex);
    loginState = {};
}
void signOut() {
    cancelLogin();
    std::lock_guard lock(mutex);
    secrets.account.refreshToken.clear();
    secrets.account.streamId.clear();
    secrets.account.server.clear();
    saveSecrets();
}

void beginLogin() {
    const auto round = ++loginRound;
    youtube::Account account;
    {
        std::lock_guard lock(mutex);
        account = secrets.account;
        loginState = {true, {}, {}, "Requesting a code..."};
    }
    std::thread([round, account]() mutable {
        youtube::Client client(java::http, account);
        const auto show = [round](Login state) {
            std::lock_guard lock(mutex);
            if (loginRound != round) return false;
            loginState = std::move(state);
            return true;
        };
        const auto code = client.beginLogin();
        if (!code) { show({false, {}, {}, client.error()}); return; }
        if (!show({true, code->page, code->userCode, {}})) return;
        auto wait = std::chrono::seconds(std::max(code->interval, 1));
        const auto end = Clock::now() + std::chrono::seconds(code->seconds);
        while (Clock::now() < end && loginRound == round) {
            std::this_thread::sleep_for(wait);
            if (loginRound != round) return;
            switch (client.pollLogin(*code)) {
                case youtube::LoginStep::Waiting: break;
                case youtube::LoginStep::SlowDown: wait += std::chrono::seconds(5); break;
                case youtube::LoginStep::Failed: show({false, {}, {}, client.error()}); return;
                case youtube::LoginStep::Done: {
                    std::lock_guard lock(mutex);
                    if (loginRound != round || secrets.account.clientId != account.clientId) return;
                    account.streamId.clear(); // It may be another channel.
                    secrets.account = account;
                    saveSecrets();
                    loginState = {false, {}, {}, "Signed in"};
                    return;
                }
            }
        }
        show({false, {}, {}, "The code has expired"});
    }).detach();
}

}
