#include "openxr_capture.hpp"
#include "log.hpp"
#include <EGL/egl.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <link.h>
#include <mutex>
#include <utility>
#include <vector>

// OVRPlugin keeps the OpenXR functions in a global table of pointers. Here OpenXR is asked for
// the address of each function, that value is searched in OVRPlugin's data and it is
// replaced. It does not depend on fixed offsets: if it does not appear exactly once, it is not touched.
namespace broadcast::openxr {
namespace {

// The minimum of openxr.h (Khronos): the memory layout is part of the standard.
using Handle = std::uint64_t;
using Result = std::int32_t;
struct Header { std::int32_t type; const Header* next; };
struct SwapchainImage { Header header; std::uint32_t image; };
struct ProjectionView {
    Header header;
    float pose[7];
    float angleLeft, angleRight, angleUp, angleDown;
    Handle swapchain;
    std::int32_t x, y, width, height;
    std::uint32_t layer;
};
struct ProjectionLayer { Header header; std::uint64_t flags; Handle space; std::uint32_t viewCount; const ProjectionView* views; };
struct ImageLayout { Header header; std::uint64_t flags; };
struct FrameEnd { Header header; std::int64_t displayTime; std::int32_t blendMode; std::uint32_t layerCount; const Header* const* layers; };
static_assert(offsetof(ProjectionView, swapchain) == 64 && sizeof(ProjectionView) == 96 && offsetof(FrameEnd, layers) == 32);
constexpr std::int32_t typeProjection = 35, typeGlesImage = 1000024002, typeImageLayout = 1000040000;

using Function = void (*)();
using GetProcAddr = Result (*)(Handle instance, const char* name, Function* function);
using Enumerate = Result (*)(Handle swapchain, std::uint32_t capacity, std::uint32_t* count, Header* images);
using Acquire = Result (*)(Handle swapchain, const void* info, std::uint32_t* index);
using Release = Result (*)(Handle swapchain, const void* info);
using EndFrame = Result (*)(Handle session, const FrameEnd* info);

Enumerate enumerate;
std::atomic<Acquire> originalAcquire;
std::atomic<Release> originalRelease;
std::atomic<EndFrame> originalEndFrame;
std::atomic<Callback> receiver;

struct Counters { std::atomic<unsigned> acquired, released, ended, noContext, unknownIndex; } counters;

std::mutex mutex; // It only protects a few copies: the three notifications usually arrive on the same thread.
// Images in the game's hands. OpenXR hands them out and takes them back in the same order.
struct Acquired { Handle swapchain; std::uint32_t index; };
std::vector<Acquired> acquired;
struct { Handle swapchain; EyeImage image; Rotation seen; } eye;

Result onAcquire(Handle swapchain, const void* info, std::uint32_t* index) {
    const auto result = originalAcquire.load()(swapchain, info, index);
    if (result >= 0 && index) {
        ++counters.acquired;
        std::lock_guard lock(mutex);
        if (acquired.size() >= acquired.capacity()) acquired.erase(acquired.begin()); // Never allocates memory.
        acquired.push_back({swapchain, *index});
    }
    return result;
}

Result onRelease(Handle swapchain, const void* info) {
    ++counters.released;
    if (const auto notify = receiver.load(std::memory_order_acquire)) {
        std::int64_t index = -1;
        EyeImage image{};
        {
            std::lock_guard lock(mutex);
            const auto entry = std::find_if(acquired.begin(), acquired.end(), [&](const auto& item) { return item.swapchain == swapchain; });
            const bool known = entry != acquired.end();
            if (eye.swapchain != 0 && eye.swapchain == swapchain) {
                image = eye.image;
                if (known) index = entry->index;
                else ++counters.unknownIndex;
            }
            if (known) acquired.erase(entry);
        }
        if (index >= 0) {
            // The image chain can be recreated with the same identifier: always ask.
            std::array<SwapchainImage, 8> images{};
            for (auto& entry : images) entry.header.type = typeGlesImage;
            std::uint32_t count = 0;
            if (eglGetCurrentContext() == EGL_NO_CONTEXT) ++counters.noContext;
            else if (enumerate(swapchain, images.size(), &count, &images[0].header) >= 0 && index < count) {
                image.texture = images[index].image;
                notify(image);
            }
        }
    }
    return originalRelease.load()(swapchain, info);
}

Result onEndFrame(Handle session, const FrameEnd* info) {
    ++counters.ended;
    for (std::uint32_t i = 0; info && i < info->layerCount; ++i) {
        const auto* header = info->layers[i];
        if (!header || header->type != typeProjection) continue;
        const auto* layer = reinterpret_cast<const ProjectionLayer*>(header);
        if (layer->viewCount == 0) continue;
        bool flipped = false;
        for (const auto* next = header->next; next; next = next->next)
            flipped |= next->type == typeImageLayout && reinterpret_cast<const ImageLayout*>(next)->flags & 1;
        const auto convert = [&](const ProjectionView& view) {
            Fov fov{std::tan(view.angleLeft), std::tan(view.angleRight), std::tan(view.angleDown), std::tan(view.angleUp)};
            if (flipped) std::swap(fov.down, fov.up);
            return EyeView{static_cast<int>(view.layer), view.x, view.y, view.width, view.height, fov};
        };
        const auto& first = layer->views[0];
        EyeImage image{0, convert(first), convert(first), 0};
        if (layer->viewCount > 1 && layer->views[1].swapchain == first.swapchain) {
            const auto& second = layer->views[1];
            image.right = convert(second);
            image.separation = std::hypot(second.pose[4] - first.pose[4], second.pose[5] - first.pose[5], second.pose[6] - first.pose[6]);
        }
        // The next image is copied before its rotation is known: it is deduced from the last two.
        const Rotation seen{first.pose[0], first.pose[1], first.pose[2], first.pose[3]};
        std::lock_guard lock(mutex);
        image.rotation = rotation::predict(eye.seen, seen);
        eye = {first.swapchain, image, seen};
        break;
    }
    return originalEndFrame.load()(session, info);
}

struct Slot { const char* name; void* replacement; void* original = nullptr; void** address = nullptr; int found = 0; };
std::array<Slot, 3> slots{{{"xrAcquireSwapchainImage", reinterpret_cast<void*>(onAcquire)},
    {"xrReleaseSwapchainImage", reinterpret_cast<void*>(onRelease)}, {"xrEndFrame", reinterpret_cast<void*>(onEndFrame)}}};

// Searches libOVRPlugin.so's writable data.
int scan(dl_phdr_info* info, std::size_t, void*) {
    if (!info->dlpi_name || !std::strstr(info->dlpi_name, "libOVRPlugin.so")) return 0;
    std::uintptr_t protectedBegin = 0, protectedEnd = 0;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& segment = info->dlpi_phdr[i];
        if (segment.p_type != PT_GNU_RELRO) continue;
        protectedBegin = info->dlpi_addr + segment.p_vaddr;
        protectedEnd = protectedBegin + segment.p_memsz;
    }
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const auto& segment = info->dlpi_phdr[i];
        if (segment.p_type != PT_LOAD || !(segment.p_flags & PF_W)) continue;
        const auto begin = info->dlpi_addr + segment.p_vaddr, end = begin + segment.p_memsz;
        for (auto at = (begin + 7) & ~std::uintptr_t{7}; at + 8 <= end; at += 8) {
            if (at >= protectedBegin && at < protectedEnd) continue;
            auto** word = reinterpret_cast<void**>(at);
            for (auto& slot : slots) if (*word == slot.original) { slot.address = word; ++slot.found; }
        }
    }
    return 1;
}

bool locate() {
    if (slots[0].address) return true; // Already located in an earlier recording.
    void* plugin = dlopen("libOVRPlugin.so", RTLD_NOW | RTLD_NOLOAD);
    void* loader = dlopen("libopenxr_loader.so", RTLD_NOW | RTLD_NOLOAD);
    if (!plugin || !loader) { LOG_ERROR("OVRPlugin or OpenXR are not loaded"); return false; }
    const auto handles = reinterpret_cast<int (*)(Handle*, Handle*)>(dlsym(plugin, "ovrp_GetNativeOpenXRHandles"));
    const auto getProcAddr = reinterpret_cast<GetProcAddr>(dlsym(loader, "xrGetInstanceProcAddr"));
    Handle instance = 0, session = 0;
    if (!handles || !getProcAddr || handles(&instance, &session) < 0 || instance == 0) { LOG_ERROR("OVRPlugin does not use OpenXR"); return false; }
    const auto find = [&](const char* name) {
        Function function = nullptr;
        return getProcAddr(instance, name, &function) >= 0 ? reinterpret_cast<void*>(function) : nullptr;
    };
    enumerate = reinterpret_cast<Enumerate>(find("xrEnumerateSwapchainImages"));
    for (auto& slot : slots) {
        slot.original = find(slot.name);
        slot.found = 0;
        if (!slot.original) { LOG_ERROR("OpenXR has no %s", slot.name); return false; }
    }
    dl_iterate_phdr(scan, nullptr);
    bool valid = enumerate != nullptr;
    for (const auto& slot : slots) {
        LOG_INFO("%s: %d matches in OVRPlugin", slot.name, slot.found);
        valid = valid && slot.found == 1;
    }
    if (!valid) {
        for (auto& slot : slots) slot.address = nullptr;
        return false;
    }
    originalAcquire = reinterpret_cast<Acquire>(slots[0].original);
    originalRelease = reinterpret_cast<Release>(slots[1].original);
    originalEndFrame = reinterpret_cast<EndFrame>(slots[2].original);
    return true;
}

}

bool install(Callback callback) {
    if (!locate()) return false;
    {
        std::lock_guard lock(mutex);
        acquired.clear();
        acquired.reserve(32);
        eye = {};
    }
    for (auto* counter : {&counters.acquired, &counters.released, &counters.ended, &counters.noContext, &counters.unknownIndex}) *counter = 0;
    receiver.store(callback, std::memory_order_release);
    for (auto& slot : slots) {
        void* expected = slot.original;
        if (__atomic_compare_exchange_n(slot.address, &expected, slot.replacement, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || expected == slot.replacement) continue;
        LOG_ERROR("%s has changed since last time", slot.name);
        uninstall();
        return false;
    }
    return true;
}

void uninstall() {
    receiver.store(nullptr, std::memory_order_release);
    for (auto& slot : slots) {
        if (!slot.address) continue;
        void* expected = slot.replacement; // If someone else changed it afterwards, leave it: ours only forwards.
        __atomic_compare_exchange_n(slot.address, &expected, slot.original, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    }
}

std::string diagnostics() {
    std::lock_guard lock(mutex);
    char text[500];
    const auto &left = eye.image.left, &right = eye.image.right;
    std::snprintf(text, sizeof text, "OpenXR: %u obtained, %u released, %u frames, %u without GL context, %u without index\n"
        "Left eye: layer %d, region %d,%d %dx%d, tangents %.3f %.3f %.3f %.3f\nRight eye: layer %d, tangents %.3f %.3f %.3f %.3f, at %.1f mm\n",
        counters.acquired.load(), counters.released.load(), counters.ended.load(), counters.noContext.load(), counters.unknownIndex.load(),
        left.layer, left.x, left.y, left.width, left.height, left.fov.left, left.fov.right, left.fov.down, left.fov.up,
        right.layer, right.fov.left, right.fov.right, right.fov.down, right.fov.up, eye.image.separation * 1000);
    return text;
}

}
