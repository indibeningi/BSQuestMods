#pragma once
// A broadcast from start to finish: copies the eye image with the GPU, encodes it together with the
// sound and hands it to the output, which reconnects on its own. The game never waits: the render
// thread draws one triangle at 720p and the audio thread copies its samples; if something falls behind,
// that part is not in the video.
#include "audio_clock.hpp"
#include "ducker.hpp"
#include "encoder.hpp"
#include "eye_copy.hpp"
#include "frame_pacer.hpp"
#include "output.hpp"
#include "spsc_queue.hpp"
#include "voice_ring.hpp"
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <semaphore>
#include <string>
#include <thread>

namespace broadcast {

class Broadcaster {
public:
    struct Options {
        VideoSettings video;
        int audioKbps = 0, audioHz = 0; // 0: no sound.
        bool adaptiveBitrate = false;
        std::shared_ptr<Output> output;
        std::string summary; // Text file with the measurements; empty: only to the log.
        int seconds = 0; // 0: until stop() is called.
        std::array<VoiceRing*, 2> voices{}; // Added to the game sound: microphone, which can lower it, and chat reading. They must outlive the broadcast.
        bool encodeGamma = false; // Only if the picture comes out too dark.
        std::function<void()> finished; // On the broadcaster thread.
        std::function<std::string()> notes; // Extra text for the summary.
    };
    enum class State { Idle, Connecting, Live, Reconnecting, Stopping };
    struct Status {
        State state = State::Idle;
        std::string message; // Last problem; empty if there is none.
        Codec codec = Codec::H264;
        int height = 0, fps = 0, kbps = 0, seconds = 0;
        unsigned dropped = 0, reconnections = 0;
        bool offline = false; // `offline`: there is no network, and it waits for it to come back.
    };

    // Main thread. false: the previous broadcast is still finishing.
    bool start(Options options);
    void stop();
    Status status();
    void renew() { renew_ = true; } // Disconnects and connects again, without ending the broadcast.
    // Can be changed in the middle of a broadcast.
    void frame(const VideoSettings& video) { fov_ = video.fov; tilt_ = video.tilt; steady_ = video.steady; level_ = video.steadyLevel; }
    void useScene(bool scene) { scene_ = scene; } // Which images to pay attention to.
    // Only in the stream. `speaking`: from 0 to 1, what is left of that volume while you speak.
    void gameVolume(float volume, float speaking) { gameVolume_ = volume; speaking_ = speaking; }
    // Render thread, with Unity's context active.
    void onEyeImage(const EyeImage& eye) noexcept;
    // Game audio thread. Samples between -1 and 1, channels interleaved.
    void onAudio(const float* samples, int count, int channels) noexcept;

private:
    static constexpr int slots = 3;
    enum class Phase { Idle, WaitingContext, ContextReady, Running, Stopping, Released };
    struct Ready { int slot; GLsync drawn; std::int64_t ns; };
    struct Sound { std::int64_t ns; int frames; std::array<std::int16_t, 1024> samples; };

    // The encoder's own context, which shares textures with Unity's.
    struct Gl {
        EGLDisplay display = EGL_NO_DISPLAY;
        EGLContext context = EGL_NO_CONTEXT;
        EGLSurface surface = EGL_NO_SURFACE;
        GLuint framebuffer = 0;
        bool open(EGLDisplay display, EGLContext share, ANativeWindow* window);
        void close();
    };

    void run();
    bool createShared();
    void present(const Ready& ready);
    bool receive(VideoEncoder::Output&& output);
    void sound();
    void send();
    bool connect();
    bool pause(std::chrono::milliseconds time); // false: it has to stop.
    std::uint32_t milliseconds(std::int64_t us) const { return static_cast<std::uint32_t>(std::max<std::int64_t>(0, us - originUs_) / 1000); }
    void report(State state, std::string message);
    void summarize(const char* outcome);
    void prepareRender();
    void releaseRender();
    void readTimer();

    Options options_;
    std::thread thread_;
    std::atomic<bool> active_{false}, stopping_{false}, scene_{false};
    std::atomic<float> fov_{120}, tilt_{0}, steady_{0}, gameVolume_{1}, speaking_{1};
    std::atomic<bool> level_{true};

    // The render thread only tries to take it; the encoder, only on phase changes.
    std::mutex mutex_;
    std::condition_variable changed_;
    Phase phase_ = Phase::Idle;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLContext share_ = EGL_NO_CONTEXT;

    VideoEncoder encoder_;
    Gl gl_;
    std::array<GLuint, slots> textures_{};
    GLuint sampler_ = 0;
    CopyProgram flat_, layered_; // sampler2D and sampler2DArray.
    bool skipsDecode_ = false;
    SpscQueue<int, slots> free_;
    SpscQueue<Ready, slots> ready_;
    std::counting_semaphore<> signal_{0};

    // Render thread only.
    struct Render {
        std::array<GLuint, slots> framebuffers{};
        std::array<GLuint, 4> timers{};
        unsigned timersStarted = 0, timersRead = 0;
        GLuint vertices = 0;
        bool prepared = false, encode = false;
        EyeTexture eye;
        std::int64_t previous = 0, copied = 0;
        Stabilizer steady;
    } render_;
    FramePacer pacer_{30};

    SpscQueue<Sound, 32> sounds_;
    std::counting_semaphore<> soundSignal_{0};
    std::atomic<bool> listening_{false};

    std::unique_ptr<SendQueue> queue_;
    std::array<flv::Bytes, 2> headers_; // By Packet::Kind. Written before its first packet.
    std::atomic<bool> written_{false}, failed_{false}, renew_{false};
    std::atomic<std::int64_t> writing_{0}; // Since when the send in progress has been waiting for the network; 0: none.
    bool finishing_ = false; // With statusMutex_.
    std::int64_t originUs_ = 0;

    std::mutex statusMutex_;
    std::condition_variable stopRequested_;
    Status status_;
    std::int64_t liveSince_ = 0;

    struct Stats {
        std::atomic<unsigned> seen, taken, dropped, encoded, keyframes, congested, timed, lostSounds;
        std::atomic<std::int64_t> cpuTotal, cpuMaximum, gpuTotal, gpuMaximum, bytes;
    } stats_;
};

}
