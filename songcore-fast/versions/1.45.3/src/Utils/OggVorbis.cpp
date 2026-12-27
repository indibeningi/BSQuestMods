#include "Utils/OggVorbis.hpp"
#include "Utils/OggDuration.hpp"
namespace SongCore::Utils {
    std::expected<float, ScanError> GetLengthFromOggVorbis(std::filesystem::path path) {
        auto duration = ReadOggDuration(path);
        if (duration < 0) return std::unexpected(ScanError::InvalidIdentificationHeader);
        return duration;
    }
}
