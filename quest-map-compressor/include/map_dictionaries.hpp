#pragma once
#include <cstddef>
#include <span>

// Generated at build time from assets/dictionaries/*.zdict, oldest first.
// A published dictionary must never be changed or removed: files on headsets
// can only be read with the exact one that wrote them.
namespace qmc::codec {
struct Dictionary {
    const unsigned char* data;
    std::size_t size;
};
std::span<const Dictionary> embeddedDictionaries() noexcept;
}
