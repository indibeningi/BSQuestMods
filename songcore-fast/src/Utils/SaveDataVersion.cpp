#include "Utils/SaveDataVersion.hpp"
#include "Utils/VersionText.hpp"
#include <fstream>

namespace SongCore {
    Version Version::noVersion(0, 0, 0);

    Version GetVersion(std::string_view data) {
        auto parts = Utils::ParseVersionText(data.substr(0, 50));
        return parts ? Version((*parts)[0], (*parts)[1], (*parts)[2]) : Version::noVersion;
    }

    Version VersionFromFilePath(std::filesystem::path const& filePath) {
        if (!std::filesystem::exists(filePath)) return Version::noVersion;
        std::ifstream file(filePath, std::ios::ate);
        auto len = std::min<std::size_t>(file.tellg(), 50);
        file.seekg(0, std::ios::beg);
        std::string startOfFile(len, 0);
        file.read(startOfFile.data(), len);
        return GetVersion(startOfFile);
    }

    Version VersionFromFileData(std::string const& data) {
        return GetVersion(data);
    }
}
