#pragma once
#include <cstdint>
#include <span>

namespace PlaylistCore {
// Reject oversized allocations before handing untrusted image bytes to Unity.
inline bool IsSafeCoverImage(std::span<const uint8_t> bytes) {
    auto allowed = [](uint32_t w, uint32_t h) { return w && h && w <= 2048 && h <= 2048; };
    if (bytes.size() >= 24 && bytes[0] == 137 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G' &&
        bytes[4] == 13 && bytes[5] == 10 && bytes[6] == 26 && bytes[7] == 10 &&
        bytes[12] == 'I' && bytes[13] == 'H' && bytes[14] == 'D' && bytes[15] == 'R') {
        auto be32 = [&](size_t p) { return uint32_t(bytes[p]) << 24 | uint32_t(bytes[p+1]) << 16 | uint32_t(bytes[p+2]) << 8 | bytes[p+3]; };
        return be32(8) == 13 && allowed(be32(16), be32(20));
    }
    if (bytes.size() < 4 || bytes[0] != 0xff || bytes[1] != 0xd8) return false;
    size_t pos = 2;
    while (pos < bytes.size()) {
        if (bytes[pos++] != 0xff) return false;
        while (pos < bytes.size() && bytes[pos] == 0xff) ++pos;
        if (pos >= bytes.size()) return false;
        auto marker = bytes[pos++];
        if (marker == 0xd9 || marker == 0xda) return false;
        if (marker == 1 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (bytes.size() - pos < 2) return false;
        size_t length = size_t(bytes[pos]) << 8 | bytes[pos+1];
        if (length < 2 || length > bytes.size() - pos) return false;
        if ((marker >= 0xc0 && marker <= 0xc3) || (marker >= 0xc5 && marker <= 0xc7) ||
            (marker >= 0xc9 && marker <= 0xcb) || (marker >= 0xcd && marker <= 0xcf)) {
            if (length < 8) return false;
            return allowed(uint32_t(bytes[pos+5]) << 8 | bytes[pos+6], uint32_t(bytes[pos+3]) << 8 | bytes[pos+4]);
        }
        pos += length;
    }
    return false;
}
}
