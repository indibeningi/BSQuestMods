#include "eye_preview.hpp"
#include "eye_copy.hpp"
#include "log.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/RenderTexture.hpp"
#include "UnityEngine/RenderTextureFormat.hpp"
#include <EGL/egl.h>
#include <chrono>
#include <mutex>

namespace broadcast::eye_preview {
namespace {

using Clock = std::chrono::steady_clock;
constexpr int width = 640, height = 360;
constexpr GLenum framebufferSrgb = 0x8DB9; // GL_FRAMEBUFFER_SRGB_EXT.

UnityW<UnityEngine::RenderTexture> target;
GLuint native = 0;
struct Request { GLuint texture = 0; float fov = 120, tilt = 0; SteadySettings steady{}; };
std::mutex mutex;
Request wanted;
void ask(const Request& request) { std::lock_guard lock(mutex); wanted = request; }

// Render thread only. Four tiny objects: kept for next time.
struct Render {
    EGLContext context = EGL_NO_CONTEXT;
    CopyProgram flat, layered;
    GLuint sampler = 0, vertices = 0, framebuffer = 0;
    EyeTexture eye;
    bool usable = false, skipsDecode = false, rawWrites = false;
    Stabilizer steady;
    Clock::time_point next{}, last{};
} render;

void prepare() {
    render = {};
    render.context = eglGetCurrentContext();
    render.sampler = copySampler(render.skipsDecode);
    render.rawWrites = hasExtension("GL_EXT_sRGB_write_control");
    glGenVertexArrays(1, &render.vertices);
    glGenFramebuffers(1, &render.framebuffer);
    render.usable = render.flat.open(false) && render.layered.open(true);
    if (!render.usable) LOG_ERROR("The preview could not be set up");
}

}

void tick(bool visible, const VideoSettings& video) {
    if (!visible) {
        if (!target) return;
        ask({}); // Before destroying it: the destroy order reaches the render thread later.
        target->Release();
        UnityEngine::Object::Destroy(target.ptr());
        target = nullptr;
        return;
    }
    if (!target) {
        target = UnityEngine::RenderTexture::New_ctor(width, height, 0, UnityEngine::RenderTextureFormat::ARGB32);
        target->Create();
        UnityEngine::Object::DontDestroyOnLoad(target.ptr());
        native = static_cast<GLuint>(reinterpret_cast<std::uintptr_t>(target->GetNativeTexturePtr().m_value.convert()));
    }
    ask({native, video.fov, video.tilt, {video.steady, video.steadyLevel}});
}

bool active() { return static_cast<bool>(target); }
UnityEngine::Texture* texture() { return target ? target.ptr() : nullptr; }
void forget() { ask({}); target = nullptr; }

void onEyeImage(const EyeImage& eye) noexcept {
    if (eye.scene || eye.left.width <= 0) return;
    Request request;
    { std::lock_guard lock(mutex); request = wanted; }
    const auto now = Clock::now();
    if (request.texture == 0 || now < render.next) return;
    const StateGuard state;
    if (render.context != eglGetCurrentContext()) prepare();
    render.next = now + std::chrono::milliseconds(30); // About 30 per second: with fewer the stabiliser cannot be appreciated.
    if (!render.usable) return;
    // Values are copied as they are, even if Unity stores this texture as sRGB.
    const bool converts = render.rawWrites && glIsEnabled(framebufferSrgb);
    if (converts) glDisable(framebufferSrgb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, render.framebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, request.texture, 0);
    render.eye.inspect(eye);
    const auto& program = render.eye.layered ? render.layered : render.flat;
    glUseProgram(program.id);
    glUniform1i(program.encode, render.eye.format == GL_SRGB8_ALPHA8 && !render.skipsDecode);
    glBindSampler(0, render.sampler);
    glBindVertexArray(render.vertices);
    constexpr float aspect = static_cast<float>(width) / height;
    const float seconds = std::chrono::duration<float>(now - render.last).count();
    render.last = now;
    const auto warp = render.steady.update(eye.left.fov, aspect, request.fov, request.tilt, request.steady, eye.rotation, seconds);
    copyEye(program, render.eye, eye.left, warp, 0, 0, width, height);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0); // So it is not retained when destroying it.
    if (converts) glEnable(framebufferSrgb);
}

}
