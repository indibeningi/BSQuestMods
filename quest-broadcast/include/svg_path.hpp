#pragma once
// Vector icons: reads the "d" attribute of an SVG (without arcs) and returns it in absolute coordinates.
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace broadcast::svg {

struct Step { char type; float x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0; }; // M, L, C or Z.

inline std::vector<Step> parse(std::string_view path) {
    std::vector<Step> out;
    const std::string text(path);
    const char* at = text.c_str();
    const auto skip = [&] { while (*at == ' ' || *at == ',' || *at == '\n') ++at; };
    const auto number = [&] { // ".5.3" is two numbers and so is "1-2".
        skip();
        std::string digits;
        if (*at == '-' || *at == '+') digits += *at++;
        bool point = false;
        while ((*at >= '0' && *at <= '9') || (*at == '.' && !point)) { point |= *at == '.'; digits += *at++; }
        return std::strtof(digits.c_str(), nullptr);
    };
    float x = 0, y = 0, startX = 0, startY = 0, controlX = 0, controlY = 0;
    char command = 0;
    while (skip(), *at) {
        if ((*at >= 'a' && *at <= 'z') || (*at >= 'A' && *at <= 'Z')) command = *at++;
        else if (!((*at >= '0' && *at <= '9') || *at == '-' || *at == '.' || *at == '+')) return {};
        const bool relative = command >= 'a';
        const float baseX = relative ? x : 0, baseY = relative ? y : 0;
        bool curve = false;
        switch (command & ~0x20) {
            case 'M': x = baseX + number(); y = baseY + number(); startX = x; startY = y; out.push_back({'M', 0, 0, 0, 0, x, y}); command = relative ? 'l' : 'L'; break;
            case 'L': x = baseX + number(); y = baseY + number(); out.push_back({'L', 0, 0, 0, 0, x, y}); break;
            case 'H': x = baseX + number(); out.push_back({'L', 0, 0, 0, 0, x, y}); break;
            case 'V': y = baseY + number(); out.push_back({'L', 0, 0, 0, 0, x, y}); break;
            case 'C': case 'S': {
                Step step{'C'};
                if ((command & ~0x20) == 'C') { step.x1 = baseX + number(); step.y1 = baseY + number(); }
                else { step.x1 = 2 * x - controlX; step.y1 = 2 * y - controlY; }
                step.x2 = baseX + number(); step.y2 = baseY + number();
                step.x = baseX + number(); step.y = baseY + number();
                controlX = step.x2; controlY = step.y2;
                x = step.x; y = step.y;
                out.push_back(step);
                curve = true;
                break;
            }
            case 'Z': x = startX; y = startY; out.push_back({'Z'}); break;
            default: return {};
        }
        if (!curve) { controlX = x; controlY = y; }
    }
    return out;
}

}
