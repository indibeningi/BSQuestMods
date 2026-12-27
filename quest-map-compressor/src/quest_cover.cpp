// Re-encodes map covers with the codecs Android already ships. They are looked
// up at run time, so the mod needs no extra library and still loads without them.
#include "quest_virtual.hpp"
#include <android/bitmap.h>
#include <dlfcn.h>
#include <algorithm>
#include <memory>

namespace qmc::quest {
namespace {
constexpr int maximumSide = 512, quality = 85;
constexpr std::int32_t srgb = 142671872; // ADATASPACE_SRGB
struct Codecs {
    int (*create)(const void*, std::size_t, void**);
    void (*destroy)(void*);
    const void* (*header)(const void*);
    std::int32_t (*width)(const void*);
    std::int32_t (*height)(const void*);
    int (*setSize)(void*, std::int32_t, std::int32_t);
    int (*setFormat)(void*, std::int32_t);
    std::size_t (*stride)(void*);
    int (*decode)(void*, void*, std::size_t, std::size_t);
    int (*compress)(const AndroidBitmapInfo*, std::int32_t, const void*, std::int32_t, std::int32_t, void*,
                    bool (*)(void*, const void*, std::size_t));
    bool ready = false;
};
const Codecs& codecs() {
    static const Codecs loaded = [] {
        Codecs value{};
        auto* library = dlopen("libjnigraphics.so", RTLD_NOW | RTLD_LOCAL);
        if (!library) return value;
        bool complete = true;
        const auto bind = [&](auto& target, const char* name) {
            target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(dlsym(library, name));
            complete = complete && target;
        };
        bind(value.create, "AImageDecoder_createFromBuffer");
        bind(value.destroy, "AImageDecoder_delete");
        bind(value.header, "AImageDecoder_getHeaderInfo");
        bind(value.width, "AImageDecoderHeaderInfo_getWidth");
        bind(value.height, "AImageDecoderHeaderInfo_getHeight");
        bind(value.setSize, "AImageDecoder_setTargetSize");
        bind(value.setFormat, "AImageDecoder_setAndroidBitmapFormat");
        bind(value.stride, "AImageDecoder_getMinimumStride");
        bind(value.decode, "AImageDecoder_decodeImage");
        bind(value.compress, "AndroidBitmap_compress");
        value.ready = complete;
        return value;
    }();
    return loaded;
}
std::vector<std::uint8_t> encodeCover(std::span<const std::uint8_t> image) {
    const auto& api = codecs();
    if (!api.ready) return {};
    void* raw = nullptr;
    if (api.create(image.data(), image.size(), &raw) != 0 || !raw) return {};
    const std::unique_ptr<void, void (*)(void*)> decoder(raw, api.destroy);
    const auto* header = api.header(raw);
    auto width = api.width(header), height = api.height(header);
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) return {};
    if (const auto side = std::max(width, height); side > maximumSide) {
        width = std::max(1, width * maximumSide / side);
        height = std::max(1, height * maximumSide / side);
        if (api.setSize(raw, width, height) != 0) return {};
    }
    if (api.setFormat(raw, ANDROID_BITMAP_FORMAT_RGBA_8888) != 0) return {};
    const auto stride = api.stride(raw);
    std::vector<std::uint8_t> pixels(stride * static_cast<std::size_t>(height));
    if (api.decode(raw, pixels.data(), stride, pixels.size()) != 0) return {};
    const AndroidBitmapInfo info{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                                 static_cast<std::uint32_t>(stride), ANDROID_BITMAP_FORMAT_RGBA_8888, 0};
    std::vector<std::uint8_t> output;
    const auto write = [](void* target, const void* data, std::size_t size) {
        auto& bytes = *static_cast<std::vector<std::uint8_t>*>(target);
        const auto* first = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), first, first + size);
        return true;
    };
    if (api.compress(&info, srgb, pixels.data(), 0 /* JPEG */, quality, &output, write) != 0) return {};
    return output;
}
}
virtualmap::CoverEncoder coverEncoder() { return codecs().ready ? encodeCover : virtualmap::CoverEncoder{}; }
}
