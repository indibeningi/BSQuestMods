#include "broadcaster.hpp"
#include "log.hpp"
#include <EGL/eglext.h>
#include <GLES2/gl2ext.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <netdb.h>
#include <utility>
#include <ctime>
#include <sys/resource.h>
#include <unistd.h>

namespace broadcast {
namespace {

using namespace std::chrono_literals;

std::int64_t now() {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1'000'000'000LL + time.tv_nsec;
}

void maximum(std::atomic<std::int64_t>& target, std::int64_t value) { if (value > target.load(std::memory_order_relaxed)) target.store(value, std::memory_order_relaxed); }

}

bool Broadcaster::Gl::open(EGLDisplay target, EGLContext share, ANativeWindow* window) {
    display = target;
    const EGLint wanted[]{EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_RECORDABLE_ANDROID, EGL_TRUE, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint count = 0;
    if (!eglChooseConfig(display, wanted, &config, 1, &count) || count == 0) { LOG_ERROR("No EGL configuration: 0x%x", eglGetError()); return false; }
    // With low priority, the GPU serves the game first.
    const EGLint low[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_CONTEXT_PRIORITY_LEVEL_IMG, EGL_CONTEXT_PRIORITY_LOW_IMG, EGL_NONE};
    const EGLint plain[]{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    context = eglCreateContext(display, config, share, low);
    if (context == EGL_NO_CONTEXT) context = eglCreateContext(display, config, share, plain);
    if (context != EGL_NO_CONTEXT) surface = eglCreateWindowSurface(display, config, window, nullptr);
    if (surface == EGL_NO_SURFACE || !eglMakeCurrent(display, surface, surface, context)) { LOG_ERROR("EGL failed: 0x%x", eglGetError()); return false; }
    eglSwapInterval(display, 0);
    glGenFramebuffers(1, &framebuffer);
    return true;
}

void Broadcaster::Gl::close() {
    if (display == EGL_NO_DISPLAY) return;
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
    if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
    *this = {};
    eglReleaseThread();
}

bool Broadcaster::start(Options options) {
    if (active_.exchange(true)) return false;
    if (thread_.joinable()) thread_.join(); // It has already finished.
    options_ = std::move(options);
    options_.video.sanitize();
    frame(options_.video);
    stopping_ = false;
    report(State::Connecting, {});
    thread_ = std::thread(&Broadcaster::run, this);
    return true;
}

void Broadcaster::stop() {
    if (!active_) return;
    {
        std::lock_guard lock(statusMutex_);
        stopping_ = true;
        if (status_.state != State::Idle) status_.state = State::Stopping;
    }
    stopRequested_.notify_all();
}

bool Broadcaster::pause(std::chrono::milliseconds time) {
    std::unique_lock lock(statusMutex_);
    return !stopRequested_.wait_for(lock, time, [&] { return stopping_.load(); });
}

void Broadcaster::report(State state, std::string message) {
    std::lock_guard lock(statusMutex_);
    if (state == State::Connecting) { status_ = {}; liveSince_ = 0; }
    if (state == State::Live && liveSince_ == 0) liveSince_ = now();
    if (state == State::Reconnecting) ++status_.reconnections;
    if (!message.empty()) LOG_ERROR("%s", message.c_str());
    status_.state = stopping_ && state != State::Idle ? State::Stopping : state;
    status_.message = std::move(message);
}

Broadcaster::Status Broadcaster::status() {
    std::lock_guard lock(statusMutex_);
    auto result = status_;
    if (liveSince_ != 0) result.seconds = static_cast<int>((now() - liveSince_) / 1'000'000'000);
    result.dropped = stats_.congested;
    return result;
}

// ---- Game audio thread ----

void Broadcaster::onAudio(const float* samples, int count, int channels) noexcept {
    if (!listening_ || channels <= 0) return;
    const auto arrived = now();
    Sound block;
    constexpr int capacity = static_cast<int>(std::tuple_size_v<decltype(block.samples)>) / 2;
    const int right = channels > 1 ? 1 : 0;
    const float volume = gameVolume_;
    for (int frame = 0, total = count / channels; frame < total; frame += block.frames) {
        block.ns = arrived + frame * 1'000'000'000LL / options_.audioHz;
        block.frames = std::min(capacity, total - frame);
        for (int i = 0; i < block.frames; ++i) {
            const auto* sample = samples + static_cast<std::ptrdiff_t>(frame + i) * channels;
            block.samples[2 * i] = gameSample(sample[0], volume);
            block.samples[2 * i + 1] = gameSample(sample[right], volume);
        }
        if (!sounds_.push(block)) ++stats_.lostSounds;
    }
    soundSignal_.release();
}

// ---- Render thread ----

void Broadcaster::prepareRender() {
    render_ = {};
    glGenVertexArrays(1, &render_.vertices);
    glGenQueries(static_cast<GLsizei>(render_.timers.size()), render_.timers.data());
    glGenFramebuffers(slots, render_.framebuffers.data());
    for (int i = 0; i < slots; ++i) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, render_.framebuffers[i]);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures_[i], 0);
    }
    render_.prepared = true;
}

void Broadcaster::releaseRender() {
    if (!render_.prepared) return;
    glDeleteFramebuffers(slots, render_.framebuffers.data());
    glDeleteQueries(static_cast<GLsizei>(render_.timers.size()), render_.timers.data());
    glDeleteVertexArrays(1, &render_.vertices);
    render_ = {};
}

void Broadcaster::readTimer() {
    while (render_.timersRead < render_.timersStarted) {
        const GLuint timer = render_.timers[render_.timersRead % render_.timers.size()];
        GLuint available = 0, elapsed = 0;
        glGetQueryObjectuiv(timer, GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) return;
        glGetQueryObjectuiv(timer, GL_QUERY_RESULT, &elapsed);
        ++render_.timersRead;
        GLint disjoint = 0;
        glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
        if (disjoint) continue;
        ++stats_.timed;
        stats_.gpuTotal += elapsed;
        maximum(stats_.gpuMaximum, elapsed);
    }
}

void Broadcaster::onEyeImage(const EyeImage& eye) noexcept {
    const auto began = now();
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) return;
    if (phase_ == Phase::WaitingContext) {
        display_ = eglGetCurrentDisplay();
        share_ = eglGetCurrentContext();
        phase_ = Phase::ContextReady;
        changed_.notify_one();
        return;
    }
    // Objects created here only exist in this context.
    if (phase_ == Phase::Idle || phase_ == Phase::ContextReady || phase_ == Phase::Released || eglGetCurrentContext() != share_) return;
    if (phase_ == Phase::Stopping) {
        releaseRender();
        phase_ = Phase::Released;
        changed_.notify_one();
        return;
    }
    if (eye.scene != scene_) return;
    ++stats_.seen;
    // Duration of a headset frame, between 120 and 72 Hz.
    const auto period = std::clamp<std::int64_t>(began - render_.previous, 8'333'333, 13'888'889);
    render_.previous = began;
    if (!eye.scene && !pacer_.take(began, period)) return;
    const auto slot = free_.pop();
    if (!slot) { ++stats_.dropped; return; }
    {
        const StateGuard state;
        if (!render_.prepared) { prepareRender(); render_.previous = began; }
        readTimer();
        const bool timing = render_.timersStarted - render_.timersRead < render_.timers.size();
        if (timing) glBeginQuery(GL_TIME_ELAPSED_EXT, render_.timers[render_.timersStarted % render_.timers.size()]);

        render_.eye.inspect(eye);
        // Reading without sRGB decoding, the values come out as the video wants them.
        render_.encode = options_.encodeGamma || (render_.eye.format == GL_SRGB8_ALPHA8 && !skipsDecode_);

        const auto& program = render_.eye.layered ? layered_ : flat_;
        const auto& video = options_.video;
        const float aspect = static_cast<float>(video.width) / static_cast<float>(video.height);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, render_.framebuffers[*slot]);
        const GLenum attachment = GL_COLOR_ATTACHMENT0;
        glInvalidateFramebuffer(GL_DRAW_FRAMEBUFFER, 1, &attachment); // Drawn in full: no need to load it.
        glUseProgram(program.id);
        glUniform1i(program.encode, render_.encode);
        glBindSampler(0, sampler_);
        glBindVertexArray(render_.vertices);
        const auto draw = [&](const EyeView& view, const Warp& warp) { copyEye(program, render_.eye, view, warp, 0, 0, video.width, video.height); };
        const float seconds = static_cast<float>(began - render_.copied) / 1e9f;
        render_.copied = began;
        draw(eye.left, eye.scene ? warpFor({}) : render_.steady.update(eye.left.fov, aspect, fov_, tilt_, {steady_, level_}, eye.rotation, seconds));

        if (timing) { glEndQuery(GL_TIME_ELAPSED_EXT); ++render_.timersStarted; }
        const auto drawn = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush(); // Without this the other context could wait forever.
        ready_.push({*slot, drawn, began});
    }
    signal_.release();
    ++stats_.taken;
    const auto elapsed = now() - began;
    stats_.cpuTotal += elapsed;
    maximum(stats_.cpuMaximum, elapsed);
}

// ---- Encoder thread ----

bool Broadcaster::createShared() {
    glGenTextures(slots, textures_.data());
    for (const auto texture : textures_) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, options_.video.width, options_.video.height);
    }
    sampler_ = copySampler(skipsDecode_);
    if (!flat_.open(false) || !layered_.open(true)) return false;
    glUseProgram(0);
    glFinish(); // From here on the other context uses them.
    return glGetError() == GL_NO_ERROR;
}

void Broadcaster::present(const Ready& ready) {
    static const auto setTime = reinterpret_cast<PFNEGLPRESENTATIONTIMEANDROIDPROC>(eglGetProcAddress("eglPresentationTimeANDROID"));
    const int width = options_.video.width, height = options_.video.height;
    glWaitSync(ready.drawn, 0, GL_TIMEOUT_IGNORED);
    glDeleteSync(ready.drawn);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, gl_.framebuffer);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures_[ready.slot], 0);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (setTime) setTime(gl_.display, gl_.surface, ready.ns);
    eglSwapBuffers(gl_.display, gl_.surface);
    // The texture goes back to the render thread once the GPU no longer reads it, so it never waits for it.
    const auto read = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    glClientWaitSync(read, GL_SYNC_FLUSH_COMMANDS_BIT, 100'000'000);
    glDeleteSync(read);
    free_.push(ready.slot);
}

bool Broadcaster::receive(VideoEncoder::Output&& output) {
    using Kind = VideoEncoder::Output::Kind;
    if (output.kind == Kind::Finished || output.kind == Kind::Failed) return false;
    constexpr auto video = static_cast<std::size_t>(Packet::Kind::Video);
    if (output.kind == Kind::Header) { if (headers_[video].empty()) headers_[video] = std::move(output.frame.body); return true; }
    ++stats_.encoded;
    stats_.keyframes += output.frame.keyframe;
    stats_.bytes += static_cast<std::int64_t>(output.frame.body.size());
    if (!queue_->push({Packet::Kind::Video, output.frame.keyframe, milliseconds(output.us), std::move(output.frame.body)})) {
        ++stats_.congested;
        encoder_.requestKeyframe();
    }
    return true;
}

// ---- Audio thread ----

void Broadcaster::sound() {
    AudioEncoder encoder;
    if (!encoder.open(options_.audioHz, options_.audioKbps)) return report(State::Live, "The stream has no sound: there is no AAC encoder");
    AudioClock clock(options_.audioHz);
    Ducker ducker;
    listening_ = true;
    bool working = true;
    while (working && !written_) {
        if (!soundSignal_.try_acquire_for(50ms)) continue;
        while (auto block = sounds_.pop()) {
            const std::span<std::int16_t> game{block->samples.data(), static_cast<std::size_t>(block->frames) * 2};
            const auto [microphone, reading] = options_.voices;
            if (microphone) {
                std::array<std::int16_t, std::tuple_size_v<decltype(block->samples)>> own{};
                const auto voice = std::span(own).first(game.size());
                microphone->mix(voice);
                ducker.mix(game, voice, static_cast<float>(block->frames) / static_cast<float>(options_.audioHz), speaking_);
            }
            if (reading) reading->mix(game);
            const auto us = clock.stamp(block->ns, block->frames) / 1000;
            working = working && encoder.encode(game, us, [&](bool header, std::int64_t at, flv::Bytes&& body) {
                if (header) headers_[static_cast<std::size_t>(Packet::Kind::Audio)] = std::move(body);
                else queue_->push({Packet::Kind::Audio, true, milliseconds(at), std::move(body)});
            });
        }
    }
    listening_ = false;
    if (!working) report(State::Live, "Sound was lost: the AAC encoder failed");
}

// ---- Output thread ----

// Tells "there is no network" from "the server refuses": the first one fixes itself.
static bool online() {
    addrinfo wanted{}, *found = nullptr;
    wanted.ai_socktype = SOCK_STREAM;
    const bool resolved = getaddrinfo("a.rtmps.youtube.com", "443", &wanted, &found) == 0;
    if (found) freeaddrinfo(found);
    return resolved;
}

// Retries more and more calmly. After several failures in a row it gives up, unless what is missing is the network.
bool Broadcaster::connect() {
    const auto offline = [&](bool value) { std::lock_guard lock(statusMutex_); if (value) status_.message.clear(); return std::exchange(status_.offline, value) != value; };
    for (int attempt = 0; !stopping_; ++attempt) {
        if (options_.output->open()) { offline(false); return true; }
        if (stopping_) break;
        if (!online()) {
            if (offline(true)) LOG_INFO("No network: waiting");
            attempt = -1;
            if (!pause(5s)) break;
            continue;
        }
        offline(false);
        LOG_ERROR("Connection %d: %s", attempt + 1, options_.output->error().c_str());
        if (attempt == 7) { report(State::Reconnecting, options_.output->error()); return false; }
        { std::lock_guard lock(statusMutex_); status_.message = options_.output->error(); }
        if (!pause(std::chrono::seconds(std::min(1 << attempt, 20)))) break;
    }
    return false;
}

void Broadcaster::send() {
    auto& output = *options_.output;
    const StreamInfo info{options_.video, encoder_.type(), options_.audioKbps, options_.audioHz};
    const int target = options_.video.bitrateKbps(info.codec);
    Bitrate bitrate(target, target / 4);
    std::array<bool, 2> introduced{};
    std::int64_t base = -1, checked = 0;
    unsigned losses = 0;
    output.begin(info);
    while (true) {
        const bool last = written_;
        const auto packet = queue_->pop(100ms);
        if (!packet) { if (last) break; continue; }
        if (base < 0) base = packet->ms; // Every connection starts from zero.
        const auto ms = static_cast<std::uint32_t>(std::max<std::int64_t>(0, packet->ms - base));
        const auto kind = static_cast<std::size_t>(packet->kind);
        const bool renewing = renew_.exchange(false);
        bool sent = !renewing;
        writing_ = now();
        if (sent && !introduced[kind]) { sent = output.write(packet->kind, ms, headers_[kind]); introduced[kind] = true; }
        sent = sent && output.write(packet->kind, ms, packet->body);
        writing_ = 0;
        if (!sent) {
            if (stopping_ || written_) break;
            report(State::Reconnecting, renewing ? "YouTube has not opened the broadcast: connecting again" : output.error());
            if (renewing) { output.close(); pause(5s); } // YouTube has to consider the signal over.
            if (!connect()) { failed_ = !stopping_; break; }
            const auto codecs = output.codecs();
            if ((info.codec == Codec::Hevc && !codecs.hevc) || (info.codec == Codec::Av1 && !codecs.av1)) {
                report(State::Reconnecting, "The server no longer accepts the codec in use");
                failed_ = true;
                break;
            }
            report(State::Live, {});
            output.begin(info);
            queue_->restart();
            encoder_.requestKeyframe();
            base = -1;
            introduced = {};
            losses = stats_.congested; // What was lost during the outage says nothing about the new connection.
            continue;
        }
        if (const auto time = now() / 1'000'000; options_.adaptiveBitrate && time - checked >= 500) {
            checked = time;
            const int before = bitrate.current();
            const bool cut = stats_.congested != losses;
            losses = stats_.congested;
            if (cut || queue_->pressure() > 0.35f) bitrate.congested(time);
            else if (queue_->pressure() < 0.1f) bitrate.healthy(time);
            if (bitrate.current() != before) {
                LOG_INFO("Bitrate: %d -> %d kb/s", before, bitrate.current());
                encoder_.setBitrate(bitrate.current());
                std::lock_guard lock(statusMutex_);
                status_.kbps = bitrate.current();
            }
        }
    }
    output.close();
}

void Broadcaster::summarize(const char* outcome) {
    const auto average = [](std::int64_t total, unsigned count) { return count ? static_cast<double>(total) / count / 1000 : 0.0; };
    char text[1200];
    std::snprintf(text, sizeof text,
        "%s\nEncoder: %s (%s)\nEye texture: %dx%d, format 0x%x, %s, gamma %s\n"
        "Frames: %u seen, %u copied, %u without a free slot, %u encoded (%u key), %u stalls, %lld bytes\n"
        "Render thread: %.0f us average, %.0f us maximum per copy\nGPU: %.0f us average, %.0f us maximum (%u samples)\nSound: %d Hz, %u blocks lost\n",
        outcome, encoder_.name().c_str(), name(encoder_.type()), render_.eye.width, render_.eye.height, render_.eye.format,
        render_.eye.layered ? "array" : "simple", render_.encode ? "applied" : "direct",
        stats_.seen.load(), stats_.taken.load(), stats_.dropped.load(), stats_.encoded.load(), stats_.keyframes.load(), stats_.congested.load(),
        static_cast<long long>(stats_.bytes), average(stats_.cpuTotal, stats_.taken), static_cast<double>(stats_.cpuMaximum) / 1000,
        average(stats_.gpuTotal, stats_.timed), static_cast<double>(stats_.gpuMaximum) / 1000, stats_.timed.load(), options_.audioHz, stats_.lostSounds.load());
    const std::string all = text + (options_.notes ? options_.notes() : "") + "Format: " + encoder_.format() + "\n";
    LOG_INFO("%s", all.c_str());
    if (std::FILE* file = options_.summary.empty() ? nullptr : std::fopen(options_.summary.c_str(), "wb")) { std::fwrite(all.data(), 1, all.size(), file); std::fclose(file); }
}

void Broadcaster::run() {
    setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), 5); // Below the game's threads.
    const char* outcome = "Correct";
    for (auto* count : {&stats_.seen, &stats_.taken, &stats_.dropped, &stats_.encoded, &stats_.keyframes, &stats_.congested, &stats_.timed, &stats_.lostSounds}) *count = 0;
    for (auto* total : {&stats_.cpuTotal, &stats_.cpuMaximum, &stats_.gpuTotal, &stats_.gpuMaximum, &stats_.bytes}) *total = 0;
    while (free_.pop()) {}
    while (ready_.pop()) {}
    while (sounds_.pop()) {}
    headers_ = {};
    failed_ = written_ = renew_ = false;
    writing_ = 0;
    pacer_ = FramePacer(options_.video.fps);
    Phase previous = Phase::Idle;
    const bool connected = connect();
    if (connected) {
        std::unique_lock lock(mutex_);
        phase_ = Phase::WaitingContext;
        changed_.wait_for(lock, 10s, [&] { return phase_ == Phase::ContextReady || stopping_; });
        previous = phase_;
        if (previous != Phase::ContextReady) phase_ = Phase::Idle;
    }
    if (stopping_) outcome = "Cancelled before starting";
    else if (!connected) outcome = "Could not connect";
    else if (previous != Phase::ContextReady) outcome = "No picture has arrived from the headset";
    else if (!encoder_.open(options_.video, options_.output->codecs())) outcome = "No hardware encoder accepted the configuration";
    else if (!gl_.open(display_, share_, encoder_.window()) || !createShared()) outcome = "Could not set up OpenGL";
    else {
        // Two seconds of video waiting at most.
        const bool withSound = options_.audioKbps > 0 && options_.audioHz > 0;
        const int kbps = options_.video.bitrateKbps(encoder_.type());
        queue_ = std::make_unique<SendQueue>(static_cast<std::size_t>(kbps) * 250, withSound);
        originUs_ = now() / 1000;
        report(State::Live, {});
        {
            std::lock_guard lock(statusMutex_);
            status_.codec = encoder_.type();
            status_.height = options_.video.height;
            status_.fps = options_.video.fps;
            status_.kbps = kbps;
        }
        std::thread sender(&Broadcaster::send, this), listener;
        if (withSound) listener = std::thread(&Broadcaster::sound, this);
        for (int i = 0; i < slots; ++i) free_.push(i);
        { std::lock_guard lock(mutex_); phase_ = Phase::Running; }
        const auto end = now() + options_.seconds * 1'000'000'000LL;
        bool open = true;
        const auto receive = [&](VideoEncoder::Output&& output) { open = this->receive(std::move(output)) && open; };
        while (open && !stopping_ && !failed_ && (options_.seconds == 0 || now() < end)) {
            if (signal_.try_acquire_for(20ms)) if (const auto ready = ready_.pop()) present(*ready);
            encoder_.drain(0, receive);
            // If the network disappears without notice, sending can stay waiting for many minutes.
            if (auto since = writing_.load(); since != 0 && now() - since > 10'000'000'000LL && writing_.compare_exchange_strong(since, 0)) {
                LOG_ERROR("Sending has been stuck for 10 s: cutting to reconnect");
                options_.output->abort();
            }
        }
        if (!open) outcome = "The encoder failed";
        if (failed_) outcome = "The connection was lost";
        {
            // The render thread releases its own objects; if the headset is stopped, do not wait any longer.
            std::unique_lock lock(mutex_);
            const auto seen = render_;
            phase_ = Phase::Stopping;
            changed_.wait_for(lock, 500ms, [&] { return phase_ == Phase::Released; });
            if (phase_ != Phase::Released) LOG_ERROR("The render thread did not respond when stopping");
            phase_ = Phase::Idle;
            render_ = seen; // Only for the summary.
            render_.prepared = false;
        }
        while (const auto ready = ready_.pop()) present(*ready);
        if (open) {
            encoder_.finish();
            for (const auto limit = now() + 2'000'000'000LL; open && now() < limit;) encoder_.drain(50'000, receive);
        }
        written_ = true;
        if (listener.joinable()) listener.join();
        // What is left in the queue has a few seconds to go out.
        finishing_ = true;
        std::thread cutter([&] {
            std::unique_lock lock(statusMutex_);
            if (!stopRequested_.wait_for(lock, 4s, [&] { return !finishing_; })) options_.output->abort();
        });
        sender.join();
        { std::lock_guard lock(statusMutex_); finishing_ = false; }
        stopRequested_.notify_all();
        cutter.join();
    }
    if (gl_.context != EGL_NO_CONTEXT) {
        glDeleteTextures(slots, textures_.data());
        glDeleteSamplers(1, &sampler_);
        flat_.close();
        layered_.close();
    }
    gl_.close();
    summarize(outcome);
    encoder_.close();
    options_.output->close();
    {
        std::lock_guard lock(statusMutex_);
        const bool fine = stopping_ || !std::strcmp(outcome, "Correct");
        if (fine) status_.message.clear();
        else if (status_.message.empty() || connected) status_.message = std::string(outcome) + (status_.message.empty() ? "" : ": " + status_.message);
        status_.state = State::Idle;
        liveSince_ = 0;
    }
    if (options_.finished) options_.finished();
    active_ = false;
}

}
