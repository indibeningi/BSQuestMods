#pragma once
#include <cstdint>
#include <algorithm>
#include <cstddef>
#include <type_traits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include "ImageHeader.hpp"
#if defined(__ANDROID__)
#include <dlfcn.h>
#endif

// Cover decoding without Unity, so it can run away from the game's main thread.
namespace PlaylistCore::Covers {
struct Pixels {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;
};
// Larger images are scaled down, like the covers prepared on the main thread.
constexpr int CoverSize = 512;

inline std::optional<std::vector<uint8_t>> DecodeBase64(std::string_view text) {
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size() / 4 * 3);
    uint32_t value = 0;
    int bits = 0;
    size_t i = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        int digit;
        if (c >= 'A' && c <= 'Z') digit = c - 'A';
        else if (c >= 'a' && c <= 'z') digit = c - 'a' + 26;
        else if (c >= '0' && c <= '9') digit = c - '0' + 52;
        else if (c == '+') digit = 62;
        else if (c == '/') digit = 63;
        else if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        else if (c == '=') break;
        else return std::nullopt;
        value = (value << 6 | digit) & 0xffffff;
        bits += 6;
        if (bits >= 8) { bits -= 8; bytes.push_back(static_cast<uint8_t>(value >> bits)); }
    }
    for (; i < text.size(); ++i)
        if (text[i] != '=' && text[i] != ' ' && text[i] != '\r' && text[i] != '\n' && text[i] != '\t') return std::nullopt;
    return bytes;
}

// Android decodes the top row first with premultiplied alpha; Unity raw texture
// data starts at the bottom row and uses straight alpha.
inline void ToUnityPixels(Pixels& image) {
    const size_t stride = static_cast<size_t>(image.width) * 4;
    for (int top = 0, bottom = image.height - 1; top < bottom; ++top, --bottom)
        std::swap_ranges(image.rgba.begin() + top * stride, image.rgba.begin() + (top + 1) * stride,
            image.rgba.begin() + bottom * stride);
    for (size_t at = 0; at + 3 < image.rgba.size(); at += 4) {
        const unsigned alpha = image.rgba[at + 3];
        if (!alpha || alpha == 255) continue;
        for (size_t c = at; c < at + 3; ++c)
            image.rgba[c] = static_cast<uint8_t>(std::min(255U, (image.rgba[c] * 255U + alpha / 2) / alpha));
    }
}

// Returns nothing when the image is invalid or the system decoder is missing;
// the caller can then fall back to Unity's decoder.
inline std::optional<Pixels> Decode([[maybe_unused]] std::string_view base64) {
#if defined(__ANDROID__)
    // AImageDecoder (libjnigraphics) exists since Android 11.
    struct Api {
        int (*create)(const void*, size_t, void**);
        void (*destroy)(void*);
        const void* (*header)(const void*);
        int32_t (*width)(const void*);
        int32_t (*height)(const void*);
        int (*format)(void*, int32_t);
        int (*target)(void*, int32_t, int32_t);
        int (*decode)(void*, void*, size_t, size_t);
    };
    static const std::optional<Api> api = []() -> std::optional<Api> {
        void* library = dlopen("libjnigraphics.so", RTLD_NOW);
        if (!library) return std::nullopt;
        Api a{};
        auto load = [&](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(dlsym(library, name));
            return function != nullptr;
        };
        if (load(a.create, "AImageDecoder_createFromBuffer") && load(a.destroy, "AImageDecoder_delete") &&
            load(a.header, "AImageDecoder_getHeaderInfo") && load(a.width, "AImageDecoderHeaderInfo_getWidth") &&
            load(a.height, "AImageDecoderHeaderInfo_getHeight") && load(a.format, "AImageDecoder_setAndroidBitmapFormat") &&
            load(a.target, "AImageDecoder_setTargetSize") && load(a.decode, "AImageDecoder_decodeImage")) return a;
        return std::nullopt;
    }();
    if (!api) return std::nullopt;
    const auto bytes = DecodeBase64(base64);
    if (!bytes || !IsSafeCoverImage(*bytes)) return std::nullopt;
    void* decoder = nullptr;
    if (api->create(bytes->data(), bytes->size(), &decoder) != 0 || !decoder) return std::nullopt;
    struct Release { void (*destroy)(void*); void* value; ~Release() { destroy(value); } } release{api->destroy, decoder};
    const void* header = api->header(decoder);
    Pixels image{api->width(header), api->height(header), {}};
    if (image.width <= 0 || image.height <= 0 || image.width > 2048 || image.height > 2048) return std::nullopt;
    constexpr int32_t rgba8888 = 1;
    if (api->format(decoder, rgba8888) != 0) return std::nullopt;
    if (image.width > CoverSize && image.height > CoverSize) {
        if (api->target(decoder, CoverSize, CoverSize) != 0) return std::nullopt;
        image.width = image.height = CoverSize;
    }
    const size_t stride = static_cast<size_t>(image.width) * 4;
    image.rgba.resize(stride * image.height);
    if (api->decode(decoder, image.rgba.data(), stride, image.rgba.size()) != 0) return std::nullopt;
    ToUnityPixels(image);
    return image;
#else
    return std::nullopt;
#endif
}
}
