#include "Utils/OggVorbis.hpp"
#include "Utils/OggDuration.hpp"
namespace SongCore::Utils {
    float GetLengthFromOggVorbis(std::filesystem::path path) { return ReadOggDuration(path); }
}
