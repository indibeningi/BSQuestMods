#include "scene_camera.hpp"
#include "follow.hpp"
#include "frame_pacer.hpp"
#include "log.hpp"
#include "spsc_queue.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "GlobalNamespace/BloomPrePass.hpp"
#include "GlobalNamespace/MainEffectController.hpp"
#include "UnityEngine/Camera.hpp"
#include "UnityEngine/GL.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Quaternion.hpp"
#include "UnityEngine/RenderTexture.hpp"
#include "UnityEngine/RenderTextureFormat.hpp"
#include "UnityEngine/StereoTargetEyeMask.hpp"
#include "UnityEngine/Time.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Vector3.hpp"
#include <GLES3/gl3.h>
#include <atomic>
#include <cmath>
#include <ctime>

namespace broadcast::scene_camera {
namespace {

using UnityEngine::Quaternion;
using UnityEngine::Vector3;

UnityW<UnityEngine::Camera> source, camera;
UnityW<UnityEngine::RenderTexture> target;
std::uint32_t native = 0;
FramePacer pacer{30};
int pacedAt = 0;
Follower follower; // Of the head; it does not glide from one scene to another: it starts again.
CameraMode mode = CameraMode::Headset;
Vector3 position;
Quaternion rotation;
int hiddenLayer = -1;

std::atomic<openxr::Callback> callback{nullptr};
SpscQueue<EyeImage, 4> images;
std::atomic<bool> lost{false}; // The texture no longer exists: ask for the new one.
void deliver(int) { // Render thread, right after drawing the scene.
    const auto image = images.pop();
    if (!image) return;
    if (!glIsTexture(image->texture)) { lost = true; return; }
    if (const auto receive = callback.load()) receive(*image);
}

std::int64_t now() {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec * 1'000'000'000LL + time.tv_nsec;
}

void release() {
    if (camera) UnityEngine::Object::Destroy(camera->get_gameObject().ptr());
    if (target) { target->Release(); UnityEngine::Object::Destroy(target.ptr()); }
    camera = nullptr;
    target = nullptr;
    source = nullptr;
    native = 0;
    follower.reset();
}

bool prepare(int width, int height, int samples) {
    auto main = UnityEngine::Camera::get_main();
    if (!main) return false;
    if (!target || target->get_width() != width || target->get_height() != height || target->get_antiAliasing() != samples) {
        if (target) { target->Release(); UnityEngine::Object::Destroy(target.ptr()); }
        target = UnityEngine::RenderTexture::New_ctor(width, height, 24, UnityEngine::RenderTextureFormat::ARGB32);
        target->set_antiAliasing(samples);
        UnityEngine::Object::DontDestroyOnLoad(target.ptr());
        if (camera) camera->set_targetTexture(target);
    }
    // When loading a song the game releases all textures and Unity recreates them with another number. Asking for it waits for the render thread: only when it changes.
    if (!target->IsCreated() || lost.exchange(false)) {
        target->Create();
        native = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(target->GetNativeTexturePtr().m_value.convert()));
        LOG_INFO("Mod camera texture: %u", native);
    }
    // Each scene of the game brings its camera, with its lights and effects.
    if (camera && source.unsafePtr() == main.unsafePtr()) return native != 0;
    if (camera) UnityEngine::Object::Destroy(camera->get_gameObject().ptr());
    source = main;
    follower.reset();
    auto* object = UnityEngine::GameObject::New_ctor("QuestBroadcastCamera");
    object->SetActive(false);
    camera = object->AddComponent<UnityEngine::Camera*>();
    camera->CopyFrom(main);
    camera->set_enabled(false); // Draws only when asked.
    camera->set_stereoTargetEye(UnityEngine::StereoTargetEyeMask::None);
    camera->set_targetTexture(target);
    if (auto bloom = main->get_gameObject()->GetComponent<GlobalNamespace::BloomPrePass*>()) {
        auto copy = object->AddComponent<GlobalNamespace::BloomPrePass*>();
        copy->_bloomPrepassRenderer = bloom->_bloomPrepassRenderer;
        copy->_bloomPrePassEffectContainer = bloom->_bloomPrePassEffectContainer;
        copy->_mode = bloom->_mode;
    }
    if (auto effect = main->get_gameObject()->GetComponent<GlobalNamespace::MainEffectController*>()) {
        auto copy = object->AddComponent<GlobalNamespace::MainEffectController*>();
        copy->_mainEffectContainer = effect->_mainEffectContainer;
        copy->_fadeValue = effect->_fadeValue;
    }
    object->SetActive(true);
    return native != 0;
}

// Turns towards where you look without copying the head tilt.
Quaternion leveled(Quaternion value) {
    const auto forward = Quaternion::op_Multiply(value, Vector3{0, 0, 1});
    return std::fabs(forward.y) > 0.98f ? value : Quaternion::LookRotation(forward, Vector3{0, 1, 0});
}

// Towards the head. Glued to it, or right above, there is no valid direction.
Quaternion towards(Vector3 from, Vector3 head, Quaternion otherwise) {
    const Vector3 way{head.x - from.x, head.y - from.y, head.z - from.z};
    return std::hypot(way.x, way.z) < 0.15f ? otherwise : Quaternion::LookRotation(way, Vector3{0, 1, 0});
}

void follow(const CameraSettings& settings, float seconds) {
    auto head = source->get_transform();
    const auto from = head->get_position();
    const auto turned = settings.mode == CameraMode::Smooth && settings.level ? leveled(head->get_rotation()) : head->get_rotation();
    const auto seen = follower.update({{from.x, from.y, from.z}, {turned.x, turned.y, turned.z, turned.w}},
        settings.smoothing * CameraSettings::smoothingDelay, settings.moveSmoothing * CameraSettings::smoothingDelay, seconds);
    const Vector3 you{seen.position[0], seen.position[1], seen.position[2]};
    const Quaternion facing{seen.turn.x, seen.turn.y, seen.turn.z, seen.turn.w};
    if (settings.mode == CameraMode::Fixed) {
        position = {settings.x, settings.y, settings.z};
        const auto still = Quaternion::Euler(settings.pitch, settings.yaw, settings.roll);
        rotation = settings.lookAtMe ? towards(position, you, still) : still;
        return;
    }
    const auto offset = rotation::apply(seen.turn, {settings.offsetX, settings.offsetY, settings.offsetZ});
    position = {you.x + offset[0], you.y + offset[1], you.z + offset[2]};
    // In Unity, a positive rotation about X looks down.
    rotation = Quaternion::op_Multiply(settings.lookAtMe ? towards(position, you, facing) : facing, Quaternion::Euler(-settings.tilt, 0, 0));
}

}

int panelLayer(bool hidden) {
    constexpr int interface = 5;
    if (!hidden) return interface;
    if (hiddenLayer < 0) {
        auto main = UnityEngine::Camera::get_main();
        if (!main) return interface;
        hiddenLayer = interface;
        // This Unity function is not in the game classes, but the engine has it.
        static const auto nameOf = reinterpret_cast<Il2CppString* (*)(int)>(il2cpp_functions::resolve_icall("UnityEngine.LayerMask::LayerToName"));
        const int seen = main->get_cullingMask();
        for (int layer = 31; nameOf && layer > 7; --layer) {
            const auto* name = nameOf(layer);
            if ((seen >> layer & 1) && (!name || name->length == 0)) { hiddenLayer = layer; break; }
        }
        LOG_INFO("Panel layer: %d", hiddenLayer);
    }
    return hiddenLayer;
}

void tick(const CameraSettings& settings, const VideoSettings& video, const CameraEffort& effort, bool live, bool preview, openxr::Callback receive) {
    if (settings.mode == CameraMode::Headset || (!live && !preview)) { if (target) release(); return; }
    const int width = static_cast<int>(static_cast<float>(video.width) * effort.scale) & ~1, height = static_cast<int>(static_cast<float>(video.height) * effort.scale) & ~1;
    if (!prepare(width, height, effort.samples)) return;
    if (settings.mode != mode) { mode = settings.mode; follower.reset(); }
    const float seconds = UnityEngine::Time::get_unscaledDeltaTime();
    follow(settings, seconds);
    const int fps = live ? effort.fps : 15;
    if (fps != pacedAt) { pacer = FramePacer(fps); pacedAt = fps; }
    if (!pacer.take(now(), std::clamp<std::int64_t>(static_cast<std::int64_t>(seconds * 1e9f), 8'333'333, 13'888'889))) return;
    camera->set_nearClipPlane(0.05f);
    camera->set_fieldOfView(settings.fov);
    camera->set_aspect(static_cast<float>(video.width) / static_cast<float>(video.height));
    const int layer = panelLayer(true);
    camera->set_cullingMask(settings.hidePanels && layer != 5 ? source->get_cullingMask() & ~(1 << layer) : source->get_cullingMask());
    camera->get_transform()->SetPositionAndRotation(position, rotation);
    camera->Render();
    if (!live) return;
    callback = receive;
    const EyeView view{0, 0, 0, width, height, {-1, 1, -1, 1}};
    if (images.push({native, view, view, 0, {}, true})) UnityEngine::GL::IssuePluginEvent(System::IntPtr(reinterpret_cast<void*>(deliver)), 0);
}

void placeHere(CameraSettings& settings) {
    auto main = UnityEngine::Camera::get_main();
    if (!main) return;
    const auto at = main->get_transform()->get_position();
    const auto angles = leveled(main->get_transform()->get_rotation()).get_eulerAngles();
    const auto wrap = [](float degrees) { return degrees > 180 ? degrees - 360 : degrees; };
    settings.x = at.x; settings.y = at.y; settings.z = at.z;
    settings.pitch = wrap(angles.x); settings.yaw = wrap(angles.y); settings.roll = 0;
    settings.sanitize();
}

UnityEngine::Texture* preview() { return camera && target ? target.ptr() : nullptr; }

void forget() {
    source = nullptr;
    camera = nullptr;
    target = nullptr;
    native = 0;
    follower.reset();
    hiddenLayer = -1;
}

}
