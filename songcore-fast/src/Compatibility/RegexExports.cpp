// Other mods (BetterSongSearch, BeatLeader, BeatSaberPlaylistsLib) do not carry parts of
// std::regex and load them from libsongcore.so. Up to 1.1.36 the info.dat version parser
// brought them in as a side effect; without them those mods fail at dlopen.
// required-exports.txt lists the symbols and the build fails if one is missing.
#include <regex>
#include <string>

extern "C" __attribute__((visibility("default"), used)) bool SongCoreFast_RegexExports(char const* text, char const* pattern) {
    std::string const data(text);
    std::regex const expression(pattern, std::regex_constants::optimize);
    std::smatch matches;
    return std::regex_search(data, matches, expression);
}
