#pragma once
// Draws text, icons and images with Android's canvas: the same font as the YouTube
// app and colour emojis, which TextMeshPro lacks. Always on background threads; the
// main one only uploads the finished texture.
#include "java_calls.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace broadcast::paint {

using Color = std::uint32_t; // ARGB.

// RGBA with all its reduced sizes one after another, bottom row first: the way Unity wants it.
struct Bitmap {
    int width = 0, height = 0;
    std::vector<std::uint8_t> pixels;
    explicit operator bool() const { return width > 0; }
};

using Image = std::shared_ptr<_jobject>; // A Java image that can be passed from one thread to another.
Image load(const std::string& url); // With memory of the last used ones. Null if not possible.
Bitmap thumbnail(const std::string& url, int size); // Square.

class Painter {
    java::Calls java_;
    float scale_;
    jobject bitmap_ = nullptr, canvas_ = nullptr, paint_ = nullptr;

    jobject font(float size, bool bold);
    void color(Color value);

public:
    struct Run {
        std::string text;
        Color color = 0xFFFFFFFF;
        bool bold = false;
        Image image{}; // In place of the text.
        float width = 0, height = 0;
    };
    struct Layout {
        struct Picture { Image image; float width, height; int offset; };
        jobject object = nullptr;
        float width = 0, height = 0, middle = 0; // `middle`: from the centre of the text to its baseline.
        std::vector<Picture> images{};
    };

    explicit Painter(float scale) : scale_(scale) {} // Pixels per unit.
    Layout layout(const std::vector<Run>& runs, float size, float width, int lines = 0);
    float measure(const std::string& text, float size, bool bold);

    void begin(float width, float height);
    void box(float x, float y, float width, float height, float radius, Color value);
    void ring(float x, float y, float radius, float thickness, float amount, Color value); // From 0 to 1, from the top.
    void icon(std::string_view path, float x, float y, float size, Color value, float grid = 24);
    void image(const Image& image, float x, float y, float width, float height, float radius = 0);
    void text(const Layout& layout, float x, float y);
    // One line; `x` is the left, the centre or the right according to `align` (0, 0.5 or 1).
    void line(const std::string& text, float x, float y, float size, bool bold, Color value, float align = 0, float maximum = 0);
    Image picture(); // To use what was drawn inside another drawing.
    Bitmap finish();
};

}
