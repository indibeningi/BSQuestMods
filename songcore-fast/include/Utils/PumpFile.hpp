#pragma once
#include "Utils/SelectionWork.hpp"

namespace SongCore::Utils {
    template<class Source>
    void PumpFileChunks(Source& source) {
        constexpr unsigned blockSize = 64 * 1024;
        for (;;) {
            SelectionWorkScope::Check();
            // Pump returns bytes transferred. SourceExhausted also waits for
            // MessageEnd, which must only occur after ALL canonical files.
            const auto transferred = source.Pump(blockSize);
            SelectionWorkScope::Check();
            if (transferred < blockSize) break;
        }
    }
}
