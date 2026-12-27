#pragma once
// UTF-8 <-> UTF-16, which is what Java uses. Anything invalid becomes "�".
#include <cstdint>
#include <string>
#include <string_view>

namespace broadcast::utf {

inline std::u16string widen(std::string_view text) {
    std::u16string out;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i++]);
        const int extra = first < 0x80 ? 0 : first >> 5 == 6 ? 1 : first >> 4 == 14 ? 2 : first >> 3 == 30 ? 3 : -1;
        std::uint32_t code = extra < 0 ? 0xFFFD : extra == 0 ? first : first & (0x3F >> extra);
        for (int left = extra; left > 0; --left) {
            if (i >= text.size() || (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) { code = 0xFFFD; break; }
            code = code << 6 | (static_cast<unsigned char>(text[i++]) & 0x3F);
        }
        if (code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) code = 0xFFFD;
        if (code < 0x10000) out += static_cast<char16_t>(code);
        else { out += static_cast<char16_t>(0xD7C0 + (code >> 10)); out += static_cast<char16_t>(0xDC00 | (code & 0x3FF)); }
    }
    return out;
}

inline std::string narrow(std::u16string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        std::uint32_t code = text[i];
        if (code >= 0xD800 && code < 0xDC00 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] < 0xE000) code = 0x10000 + ((code & 0x3FF) << 10) + (text[++i] & 0x3FFu);
        else if (code >= 0xD800 && code < 0xE000) code = 0xFFFD;
        if (code < 0x80) out += static_cast<char>(code);
        else if (code < 0x800) { out += static_cast<char>(0xC0 | code >> 6); out += static_cast<char>(0x80 | (code & 0x3F)); }
        else if (code < 0x10000) { out += static_cast<char>(0xE0 | code >> 12); out += static_cast<char>(0x80 | (code >> 6 & 0x3F)); out += static_cast<char>(0x80 | (code & 0x3F)); }
        else { out += static_cast<char>(0xF0 | code >> 18); out += static_cast<char>(0x80 | (code >> 12 & 0x3F)); out += static_cast<char>(0x80 | (code >> 6 & 0x3F)); out += static_cast<char>(0x80 | (code & 0x3F)); }
    }
    return out;
}

}
