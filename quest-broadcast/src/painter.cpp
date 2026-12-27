#include "painter.hpp"
#include "java_net.hpp"
#include "log.hpp"
#include "svg_path.hpp"
#include <algorithm>
#include <android/bitmap.h>
#include <cmath>
#include <list>
#include <mutex>

namespace broadcast::paint {
namespace {

Image keep(java::Calls& java, jobject object) {
    if (!java.ok() || !object) return nullptr;
    return {static_cast<_jobject*>(java->NewGlobalRef(object)), [](_jobject* held) { if (auto* env = java::environment()) env->DeleteGlobalRef(held); }};
}

// Colours come premultiplied by transparency. They are reduced like that and undone at the end:
// otherwise the edges would darken.
Bitmap convert(const std::uint8_t* source, int width, int height, std::size_t stride) {
    Bitmap out{width, height, {}};
    std::vector<std::uint8_t> level(static_cast<std::size_t>(width) * height * 4);
    for (int y = 0; y < height; ++y) std::copy_n(source + static_cast<std::size_t>(height - 1 - y) * stride, static_cast<std::size_t>(width) * 4, level.data() + static_cast<std::size_t>(y) * width * 4);
    out.pixels.reserve(level.size() * 4 / 3 + 64);
    while (true) {
        for (std::size_t i = 0; i < level.size(); i += 4) {
            const unsigned alpha = level[i + 3];
            for (std::size_t c = 0; c < 3; ++c) out.pixels.push_back(static_cast<std::uint8_t>(alpha == 0 ? 0 : std::min(255u, (level[i + c] * 255u + alpha / 2) / alpha)));
            out.pixels.push_back(static_cast<std::uint8_t>(alpha));
        }
        if (width == 1 && height == 1) return out;
        const int nextWidth = std::max(1, width / 2), nextHeight = std::max(1, height / 2);
        std::vector<std::uint8_t> next(static_cast<std::size_t>(nextWidth) * nextHeight * 4);
        for (int y = 0; y < nextHeight; ++y) for (int x = 0; x < nextWidth; ++x) for (int c = 0; c < 4; ++c) {
            const auto at = [&](int px, int py) { return static_cast<unsigned>(level[(static_cast<std::size_t>(std::min(py, height - 1)) * width + std::min(px, width - 1)) * 4 + c]); };
            next[(static_cast<std::size_t>(y) * nextWidth + x) * 4 + c] = static_cast<std::uint8_t>((at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
        }
        level = std::move(next);
        width = nextWidth;
        height = nextHeight;
    }
}

Bitmap read(java::Calls& java, jobject bitmap) {
    AndroidBitmapInfo info{};
    void* pixels = nullptr;
    if (!java.ok() || !bitmap || AndroidBitmap_getInfo(java.operator->(), bitmap, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888
        || AndroidBitmap_lockPixels(java.operator->(), bitmap, &pixels) != 0) return {};
    auto out = convert(static_cast<const std::uint8_t*>(pixels), static_cast<int>(info.width), static_cast<int>(info.height), info.stride);
    AndroidBitmap_unlockPixels(java.operator->(), bitmap);
    return out;
}

jobject newBitmap(java::Calls& java, int width, int height) {
    return java.callStatic("android/graphics/Bitmap", "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;", width, height,
        java.constant("android/graphics/Bitmap$Config", "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
}

}

Image load(const std::string& url) {
    static std::mutex mutex;
    static std::list<std::pair<std::string, Image>> recent; // The first one is the last used.
    if (!url.starts_with("https://")) return nullptr;
    {
        std::lock_guard lock(mutex);
        const auto found = std::find_if(recent.begin(), recent.end(), [&](const auto& item) { return item.first == url; });
        if (found != recent.end()) { recent.splice(recent.begin(), recent, found); return recent.front().second; }
    }
    const auto response = java::http({"GET", url, {}, {}, {}, {}});
    if (response.status != 200) return nullptr;
    java::Calls java;
    const auto data = java.bytes({reinterpret_cast<const std::uint8_t*>(response.body.data()), response.body.size()});
    const auto image = keep(java, java.callStatic("android/graphics/BitmapFactory", "decodeByteArray", "([BII)Landroid/graphics/Bitmap;", data, 0, static_cast<jint>(response.body.size())));
    if (!image) return nullptr;
    std::lock_guard lock(mutex);
    recent.emplace_front(url, image);
    if (recent.size() > 300) recent.pop_back();
    return image;
}

Bitmap thumbnail(const std::string& url, int size) {
    const auto image = load(url);
    if (!image) return {};
    Painter painter(1);
    painter.begin(static_cast<float>(size), static_cast<float>(size));
    painter.image(image, 0, 0, static_cast<float>(size), static_cast<float>(size));
    return painter.finish();
}

jobject Painter::font(float size, bool bold) {
    const auto paint = java_.create("android/text/TextPaint", "(I)V", 1 | 2 | 128); // Smoothing, filtering and text without pixel snapping.
    java_.call(paint, "setTextSize", "(F)V", size);
    java_.call<jobject>(paint, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;",
        java_.callStatic("android/graphics/Typeface", "create", "(Ljava/lang/String;I)Landroid/graphics/Typeface;", java_.string(bold ? "sans-serif-medium" : "sans-serif"), 0));
    java_.call(paint, "setColor", "(I)V", -1);
    return paint;
}

void Painter::color(Color value) { java_.call(paint_, "setColor", "(I)V", static_cast<jint>(value)); }

float Painter::measure(const std::string& text, float size, bool bold) {
    return java_.call<jfloat>(font(size, bold), "measureText", "(Ljava/lang/String;)F", java_.string(text));
}

Painter::Layout Painter::layout(const std::vector<Run>& runs, float size, float width, int lines) {
    const auto text = java_.create("android/text/SpannableStringBuilder", "()V");
    const auto medium = java_.callStatic("android/graphics/Typeface", "create", "(Ljava/lang/String;I)Landroid/graphics/Typeface;", java_.string("sans-serif-medium"), 0);
    // Android rests images on the text baseline and YouTube centres them: here only the gap
    // is reserved, and `text` draws them in place.
    Layout out;
    out.middle = size * 0.36f;
    float below = 0; // How far below the text the tallest image goes.
    for (const auto& run : runs) {
        if (!java_.ok()) return {};
        if (java_->PushLocalFrame(24) != 0) return {}; // A message can carry dozens of emojis.
        const auto from = java_.call<jint>(text, "length", "()I");
        java_.call<jobject>(text, "append", "(Ljava/lang/CharSequence;)Landroid/text/SpannableStringBuilder;", java_.string(run.image ? "\xEF\xBF\xBC" : run.text));
        const auto to = java_.call<jint>(text, "length", "()I");
        const auto span = [&](jobject what) { if (to > from) java_.call(text, "setSpan", "(Ljava/lang/Object;III)V", what, from, to, 33); };
        if (run.image) {
            const auto gap = java_.create("android/graphics/drawable/ColorDrawable", "(I)V", 0);
            java_.call(gap, "setBounds", "(IIII)V", 0, 0, static_cast<jint>(std::ceil(run.width)), static_cast<jint>(std::ceil(run.height / 2 + out.middle)));
            span(java_.create("android/text/style/ImageSpan", "(Landroid/graphics/drawable/Drawable;)V", gap));
            out.images.push_back({run.image, run.width, run.height, from});
            below = std::max(below, run.height / 2 - out.middle - size * 0.24f);
        } else {
            span(java_.create("android/text/style/ForegroundColorSpan", "(I)V", static_cast<jint>(run.color)));
            if (run.bold) span(java_.create("android/text/style/TypefaceSpan", "(Landroid/graphics/Typeface;)V", medium));
        }
        java_->PopLocalFrame(nullptr);
    }
    const auto length = java_.call<jint>(text, "length", "()I");
    const auto builder = java_.callStatic("android/text/StaticLayout$Builder", "obtain", "(Ljava/lang/CharSequence;IILandroid/text/TextPaint;I)Landroid/text/StaticLayout$Builder;",
        text, 0, length, font(size, false), static_cast<jint>(width));
    if (below > 0) java_.call<jobject>(builder, "setLineSpacing", "(FF)Landroid/text/StaticLayout$Builder;", below, 1.f);
    if (lines > 0) {
        java_.call<jobject>(builder, "setMaxLines", "(I)Landroid/text/StaticLayout$Builder;", lines);
        java_.call<jobject>(builder, "setEllipsize", "(Landroid/text/TextUtils$TruncateAt;)Landroid/text/StaticLayout$Builder;", java_.constant("android/text/TextUtils$TruncateAt", "END", "Landroid/text/TextUtils$TruncateAt;"));
    }
    const auto built = java_.call<jobject>(builder, "build", "()Landroid/text/StaticLayout;");
    out.object = built;
    out.height = static_cast<float>(java_.call<jint>(built, "getHeight", "()I")) + below; // Android does not add the spacing to the last line.
    for (int i = 0, count = java_.call<jint>(built, "getLineCount", "()I"); i < count; ++i) out.width = std::max(out.width, java_.call<jfloat>(built, "getLineWidth", "(I)F", i));
    return java_.ok() ? out : Layout{};
}

void Painter::begin(float width, float height) {
    const auto pixels = [&](float units) { return std::clamp(static_cast<jint>(std::ceil(units * scale_)), 1, 4096); };
    bitmap_ = newBitmap(java_, pixels(width), pixels(height));
    canvas_ = java_.create("android/graphics/Canvas", "(Landroid/graphics/Bitmap;)V", bitmap_);
    java_.call(canvas_, "scale", "(FF)V", scale_, scale_);
    paint_ = java_.create("android/graphics/Paint", "(I)V", 1 | 2);
}

void Painter::box(float x, float y, float width, float height, float radius, Color value) {
    color(value);
    java_.call(canvas_, "drawRoundRect", "(FFFFFFLandroid/graphics/Paint;)V", x, y, x + width, y + height, radius, radius, paint_);
}

void Painter::ring(float x, float y, float radius, float thickness, float amount, Color value) {
    const auto style = [&](const char* name) { java_.call(paint_, "setStyle", "(Landroid/graphics/Paint$Style;)V", java_.constant("android/graphics/Paint$Style", name, "Landroid/graphics/Paint$Style;")); };
    color(value);
    style("STROKE");
    java_.call(paint_, "setStrokeWidth", "(F)V", thickness);
    java_.call(canvas_, "drawArc", "(FFFFFFZLandroid/graphics/Paint;)V", x - radius, y - radius, x + radius, y + radius, -90.f, 360.f * amount, JNI_FALSE, paint_);
    style("FILL");
}

void Painter::icon(std::string_view data, float x, float y, float size, Color value, float grid) {
    const auto path = java_.create("android/graphics/Path", "()V");
    const float k = size / grid;
    for (const auto& step : svg::parse(data)) switch (step.type) {
        case 'M': java_.call(path, "moveTo", "(FF)V", x + step.x * k, y + step.y * k); break;
        case 'L': java_.call(path, "lineTo", "(FF)V", x + step.x * k, y + step.y * k); break;
        case 'C': java_.call(path, "cubicTo", "(FFFFFF)V", x + step.x1 * k, y + step.y1 * k, x + step.x2 * k, y + step.y2 * k, x + step.x * k, y + step.y * k); break;
        default: java_.call(path, "close", "()V");
    }
    color(value);
    java_.call(canvas_, "drawPath", "(Landroid/graphics/Path;Landroid/graphics/Paint;)V", path, paint_);
}

void Painter::image(const Image& image, float x, float y, float width, float height, float radius) {
    if (!image) return;
    const auto area = java_.create("android/graphics/RectF", "(FFFF)V", x, y, x + width, y + height);
    color(0xFFFFFFFF); // Otherwise it would inherit the transparency of the last thing drawn.
    if (radius <= 0) { java_.call(canvas_, "drawBitmap", "(Landroid/graphics/Bitmap;Landroid/graphics/Rect;Landroid/graphics/RectF;Landroid/graphics/Paint;)V", image.get(), nullptr, area, paint_); return; }
    // Clipping with a paint leaves smooth edges; with clipPath they would be jagged.
    const auto tile = java_.constant("android/graphics/Shader$TileMode", "CLAMP", "Landroid/graphics/Shader$TileMode;");
    const auto shader = java_.create("android/graphics/BitmapShader", "(Landroid/graphics/Bitmap;Landroid/graphics/Shader$TileMode;Landroid/graphics/Shader$TileMode;)V", image.get(), tile, tile);
    const auto matrix = java_.create("android/graphics/Matrix", "()V");
    java_.call(matrix, "setScale", "(FF)V", width / static_cast<float>(std::max<jint>(1, java_.call<jint>(image.get(), "getWidth", "()I"))), height / static_cast<float>(std::max<jint>(1, java_.call<jint>(image.get(), "getHeight", "()I"))));
    java_.call<jboolean>(matrix, "postTranslate", "(FF)Z", x, y);
    java_.call(shader, "setLocalMatrix", "(Landroid/graphics/Matrix;)V", matrix);
    java_.call<jobject>(paint_, "setShader", "(Landroid/graphics/Shader;)Landroid/graphics/Shader;", shader);
    java_.call(canvas_, "drawRoundRect", "(FFFFFFLandroid/graphics/Paint;)V", x, y, x + width, y + height, radius, radius, paint_);
    java_.call<jobject>(paint_, "setShader", "(Landroid/graphics/Shader;)Landroid/graphics/Shader;", nullptr);
}

void Painter::text(const Layout& layout, float x, float y) {
    if (!layout.object) return;
    java_.call<jint>(canvas_, "save", "()I");
    java_.call(canvas_, "translate", "(FF)V", x, y);
    java_.call(layout.object, "draw", "(Landroid/graphics/Canvas;)V", canvas_);
    for (const auto& item : layout.images) {
        if (!java_.ok() || java_->PushLocalFrame(8) != 0) break;
        const auto row = java_.call<jint>(layout.object, "getLineForOffset", "(I)I", item.offset);
        const auto base = java_.call<jint>(layout.object, "getLineBaseline", "(I)I", row);
        const auto left = java_.call<jfloat>(layout.object, "getPrimaryHorizontal", "(I)F", item.offset) - (java_.call<jboolean>(layout.object, "isRtlCharAt", "(I)Z", item.offset) ? item.width : 0);
        image(item.image, left, static_cast<float>(base) - layout.middle - item.height / 2, item.width, item.height);
        java_->PopLocalFrame(nullptr);
    }
    java_.call(canvas_, "restore", "()V");
}

void Painter::line(const std::string& value, float x, float y, float size, bool bold, Color shade, float align, float maximum) {
    const auto shown = layout({{value, shade, bold}}, size, maximum > 0 ? maximum : 4000, 1);
    text(shown, x - shown.width * align, y - shown.height / 2);
}

Image Painter::picture() { return keep(java_, bitmap_); }
Bitmap Painter::finish() {
    auto out = read(java_, bitmap_);
    if (!java_.ok()) LOG_ERROR("Drawing: %s", java_.error().c_str());
    if (bitmap_ && java_.ok()) java_.call(bitmap_, "recycle", "()V");
    return out;
}

}
