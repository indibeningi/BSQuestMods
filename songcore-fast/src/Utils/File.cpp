#include "Utils/File.hpp"
#include "Utils/Cache.hpp"
#include "Utils/BoundedFile.hpp"
#include "Utils/MapData.hpp"
#include "logging.hpp"

#include "beatsaber-hook/shared/utils/il2cpp-utils.hpp"
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <filesystem>
#include <fstream>
#include "paper2_scotland2/shared/utfcpp/source/utf8.h"

namespace SongCore::Utils {
    static thread_local InfoTextScope* infoReadScope = nullptr;
    InfoTextScope::InfoTextScope(const std::filesystem::path& directory)
        : document(directory, CachedFileExists), text(utf8::utf8to16(document.bytes)), previous(infoReadScope) {
        infoReadScope = this;
        SetCatalogInfo(directory, document.path, document.bytes);
    }
    InfoTextScope::~InfoTextScope() { infoReadScope = previous; }
    std::filesystem::path GetInfoPath(const std::filesystem::path& directory) {
        if (infoReadScope && infoReadScope->document.path.parent_path() == directory) return infoReadScope->document.path;
        auto path = directory / "info.dat";
        if (!CachedFileExists(path)) path = directory / "Info.dat";
        return CachedFileExists(path) ? path : std::filesystem::path{};
    }
    std::vector<std::filesystem::path> GetFolders(std::filesystem::path path) {
        std::vector<std::filesystem::path> dirs;
        if (!std::filesystem::is_directory(path)) {
            return {};
        }

        std::error_code error;
        auto directory_iter = std::filesystem::directory_iterator(path, std::filesystem::directory_options::none, error);

        for (auto const& entry : directory_iter) {
            if (entry.is_directory()) {
                dirs.emplace_back(entry);
            }
        }

        return dirs;
    }

    std::vector<std::string> GetFolders(std::string_view path) {
        std::vector<std::string> dirs;
        if (!std::filesystem::is_directory(path)) {
            return dirs;
        }

        std::error_code error;
        auto directory_iter = std::filesystem::directory_iterator(path, std::filesystem::directory_options::none, error);

        for (auto const& entry : directory_iter) {
            if (entry.is_directory()) {
                dirs.push_back(entry.path().string());
            }
        }

        return dirs;
    }

    std::u16string ReadText(std::string_view path){
        if(!fileexists(path))
            return u"";
        std::basic_ifstream<char16_t> fileStream(path.data(), std::ifstream::in);
        if(!fileStream.is_open())
            return u"";
        std::u16string text((std::istreambuf_iterator<char16_t>(fileStream)), std::istreambuf_iterator<char16_t>());
        return text;
    }

    std::u16string ReadText(std::filesystem::path path) {
        if (infoReadScope && infoReadScope->document.path == path) return infoReadScope->text;
        if(!std::filesystem::exists(path))
            return u"";
        if (IsCompressedMapData(path)) {
            auto data = ReadCompressedMapData(path);
            if (!data) return u"";
            if (data->starts_with("\xef\xbb\xbf")) data->erase(0, 3);
            return utf8::utf8to16(*data);
        }
        std::basic_ifstream<char16_t> fileStream(path, std::ifstream::in);
        if(!fileStream.is_open())
            return u"";
        return std::u16string((std::istreambuf_iterator<char16_t>(fileStream)), std::istreambuf_iterator<char16_t>());
    }

    const char* ReadBytes(std::string_view path, size_t& size_out) {
        size_out = 0;
        try {
            auto bytes = ReadBoundedFile(std::filesystem::path(std::string(path)), 64 * 1024 * 1024);
            auto data = std::make_unique<char[]>(bytes.size());
            std::copy(bytes.begin(), bytes.end(), data.get());
            size_out = bytes.size();
            return data.release();
        } catch (const std::exception& e) { WARNING("Cannot read bytes: {}", e.what()); return nullptr; }
    }
}
