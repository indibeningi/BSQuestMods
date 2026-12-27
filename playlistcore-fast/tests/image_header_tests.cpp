#include "ImageHeader.hpp"
#include <array>
#include <iostream>
#include <stdexcept>
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        std::array<uint8_t,24> png{137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,2,0,0,0,2,0};
        check(PlaylistCore::IsSafeCoverImage(png), "valid PNG header rejected");
        for (size_t n=0;n<png.size();++n) check(!PlaylistCore::IsSafeCoverImage(std::span(png).first(n)), "truncated PNG accepted");
        png[16]=127; check(!PlaylistCore::IsSafeCoverImage(png), "oversized PNG accepted");
        std::array<uint8_t,12> jpg{0xff,0xd8,0xff,0xc0,0,8,8,2,0,2,0,3};
        check(PlaylistCore::IsSafeCoverImage(jpg), "valid JPEG header rejected");
        jpg[7]=0xff; check(!PlaylistCore::IsSafeCoverImage(jpg), "oversized JPEG accepted");
        jpg[7]=2; jpg[4]=0xff; check(!PlaylistCore::IsSafeCoverImage(jpg), "truncated JPEG segment accepted");
        std::cout << "Cover image dimensions and truncated header tests passed\n";
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
