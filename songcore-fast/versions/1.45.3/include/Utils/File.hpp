#pragma once

#include <vector>
#include <string>
#include <string_view>
#include <filesystem>
#include "Utils/InfoDocument.hpp"

namespace SongCore::Utils {
    struct InfoTextScope {
        InfoDocument document;
        std::u16string text;
        InfoTextScope* previous;
        explicit InfoTextScope(const std::filesystem::path& directory);
        ~InfoTextScope();
        InfoTextScope(const InfoTextScope&) = delete;
        InfoTextScope& operator=(const InfoTextScope&) = delete;
    };
    std::filesystem::path GetInfoPath(const std::filesystem::path& directory);
    std::vector<std::string> GetFolders(std::string_view path);
    std::vector<std::filesystem::path> GetFolders(std::filesystem::path path);

    std::u16string ReadText(std::string_view path);
    std::u16string ReadText(std::filesystem::path path);

    const char* ReadBytes(std::string_view path, size_t& size_out);
}
