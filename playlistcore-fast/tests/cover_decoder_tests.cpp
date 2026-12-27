#include "CoverDecoder.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

static void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    using namespace PlaylistCore::Covers;
    try {
        const std::vector<uint8_t> abc{'a', 'b', 'c', 'd'};
        check(DecodeBase64("YWJjZA==") == abc, "base64 with padding");
        check(DecodeBase64("YWJj\r\nZA") == abc, "base64 with line breaks and no padding");
        check(DecodeBase64("") == std::vector<uint8_t>{}, "empty base64");
        check(!DecodeBase64("YW*j") && !DecodeBase64("YWJj=x"), "invalid base64 must be rejected");
        const std::string long_text(4000, '/');
        check(DecodeBase64(long_text) == std::vector<uint8_t>(3000, 0xff), "long input");
        // Two rows of one pixel: rows swap and premultiplied colour is restored.
        Pixels image{1, 2, {10, 20, 30, 255, 64, 32, 0, 128}};
        ToUnityPixels(image);
        check(image.rgba == std::vector<uint8_t>({128, 64, 0, 128, 10, 20, 30, 255}), "flip and unpremultiply");
        check(!Decode("YWJj"), "non-image data must not decode");
        std::cout << "cover decoder passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
