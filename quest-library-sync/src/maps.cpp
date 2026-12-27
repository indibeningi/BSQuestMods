#include "sync.hpp"
#include "sha1.hpp"
#include "storage.hpp"
#include <miniz.h>
#include <algorithm>
#include <fstream>
#include <set>

namespace qls {
namespace {
void require(bool ok, const char* error) { if (!ok) throw std::runtime_error(error); }
std::string safeName(const std::string& name) {
    require(!name.empty() && name.find_first_of("\\:") == std::string::npos && name.find('\0') == std::string::npos, "Unsafe map filename");
    fs::path path(name);
    require(!path.is_absolute() && !path.has_root_name(), "Absolute map filename");
    for (const auto& part : path) require(part != ".." && part != ".", "Map path traversal");
    return path.generic_string();
}
fs::path localFile(const fs::path& root, const std::string& name) {
    auto path = root / safeName(name);
    for (auto at = path; at != root && !at.empty(); at = at.parent_path())
        require(!fs::is_symlink(fs::symlink_status(at)), "Symlink in map");
    require(fs::is_regular_file(path), "Missing referenced map file");
    return path;
}
void hashFile(Sha1& hash, const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    require(bool(input), "Cannot read map file");
    std::array<char, 65536> buffer;
    while (input) { input.read(buffer.data(), buffer.size()); hash.add(buffer.data(), static_cast<size_t>(input.gcount())); }
    require(!input.bad(), "Map file read failed");
}
CompressedMapReader compressedReader = nullptr;
// Like hashFile, but over the original content of a compressed data file.
void hashMapData(Sha1& hash, const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    require(bool(input), "Cannot read map file");
    unsigned char head[4]{};
    input.read(reinterpret_cast<char*>(head), sizeof(head));
    if (input.gcount() == 4 && head[0] == 0x28 && head[1] == 0xB5 && head[2] == 0x2F && head[3] == 0xFD) {
        // A wrong hash would download a second copy of this song, so fail instead.
        require(compressedReader != nullptr, "Compressed map data needs Quest Map Compressor");
        const auto data = compressedReader(file);
        require(data.has_value(), "Cannot decompress map data");
        hash.add(data->data(), data->size());
        return;
    }
    hashFile(hash, file);
}
std::vector<std::string> references(const Json& info, const std::string& name) {
    std::vector<std::string> result{name};
    if (info.contains("_songFilename")) {
        for (const auto& set : info.at("_difficultyBeatmapSets"))
            for (const auto& diff : set.at("_difficultyBeatmaps")) result.push_back(diff.at("_beatmapFilename").get<std::string>());
    } else {
        result.push_back(info.at("audio").at("audioDataFilename").get<std::string>());
        for (const auto& diff : info.at("difficultyBeatmaps")) {
            result.push_back(diff.at("beatmapDataFilename").get<std::string>());
            result.push_back(diff.at("lightshowDataFilename").get<std::string>());
        }
    }
    require(result.size() > 1 && result.size() < 512, "Empty or oversized map difficulty list");
    return result;
}
}
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}
bool validHash(const std::string& hash) {
    return hash.size() == 40 && std::all_of(hash.begin(), hash.end(), [](unsigned char c) { return std::isxdigit(c); });
}
std::string readText(const fs::path& path, uint64_t limit) {
    require(fs::is_regular_file(path) && !fs::is_symlink(fs::symlink_status(path)), "Not a regular file");
    require(fs::file_size(path) <= limit, "File exceeds size limit");
    std::ifstream input(path, std::ios::binary); require(bool(input), "Cannot open file");
    std::string text; std::array<char, 65536> buffer;
    while (input) {
        input.read(buffer.data(), buffer.size());
        text.append(buffer.data(), static_cast<size_t>(input.gcount()));
        require(text.size() <= limit, "File grew beyond size limit");
    }
    require(!input.bad(), "Cannot read file"); return text;
}
Json parseJson(const std::string& text) {
    int depth = 0; bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) { if (c == '\\') ++i; else if (c == '"') quoted = false; }
        else if (c == '"') quoted = true;
        else if (c == '[' || c == '{') require(++depth <= 100, "JSON nested too deeply");
        else if (c == ']' || c == '}') --depth;
    }
    return Json::parse(text);
}
void setCompressedMapReader(CompressedMapReader reader) { compressedReader = reader; }
namespace {
Json readInfo(const fs::path& directory, std::string& name) {
    name = fs::exists(directory / "Info.dat") ? "Info.dat" : "info.dat";
    return parseJson(readText(localFile(directory, name), 4 * 1024 * 1024));
}
std::string songFile(const Json& info) {
    return info.contains("_songFilename") ? info.at("_songFilename").get<std::string>() : info.at("audio").at("songFilename").get<std::string>();
}
}
bool completeMap(const fs::path& directory) {
    try {
        std::string name; const auto info = readInfo(directory, name);
        for (const auto& ref : references(info, name)) localFile(directory, ref);
        return fs::file_size(localFile(directory, songFile(info))) > 0;
    } catch (const std::exception&) { return false; }
}
std::string mapHash(const fs::path& directory, std::vector<std::string>* used) {
    std::string name; const auto info = readInfo(directory, name);
    const auto audio = songFile(info);
    require(fs::file_size(localFile(directory, audio)) > 0, "Map audio missing or empty");
    Sha1 hash;
    const auto refs = references(info, name);
    for (const auto& ref : refs) hashMapData(hash, localFile(directory, ref));
    if (used) { *used = refs; used->push_back(audio); }
    return hash.finish();
}
// Quest Map Compressor leaves generated previews inside map folders, and a
// temporary if the game closes while it writes. They are not map content and can
// appear between planning and applying a change.
bool generatedFile(const fs::path& file) {
    const auto name = file.filename().string();
    return (name.starts_with("qmc-preview-") && name.ends_with(".ogg")) || name.ends_with(".qmc-tmp");
}
std::string treeHash(const fs::path& directory) {
    require(fs::is_directory(directory) && !fs::is_symlink(fs::symlink_status(directory)), "Not a regular map directory");
    std::vector<fs::path> files;
    for (const auto& item : fs::recursive_directory_iterator(directory)) {
        require(!item.is_symlink(), "Symlink in map directory");
        if (item.is_regular_file()) { if (!generatedFile(item.path())) files.push_back(item.path()); }
        else require(item.is_directory(), "Special file in map directory");
    }
    std::sort(files.begin(), files.end()); Sha1 hash;
    for (const auto& file : files) {
        const auto name = file.lexically_relative(directory).generic_string();
        const auto header = std::to_string(name.size()) + ":" + name + ":" + std::to_string(fs::file_size(file)) + ":";
        hash.add(header.data(), header.size()); hashFile(hash, file);
    }
    return hash.finish();
}
namespace {
struct Entry { mz_uint index; std::string name; uint64_t size; };
struct Archive {
    mz_zip_archive zip{};
    bool open = false;
    ~Archive() { if (open) mz_zip_reader_end(&zip); }
};
void check(bool ok, const char* error) { if (!ok) throw PermanentError(error); }
// Validates the central directory and returns the files sorted like treeHash.
std::vector<Entry> openArchive(Archive& archive, const Payload& source, uint64_t& total) {
    auto& zip = archive.zip;
    archive.open = source.onDisk() ? mz_zip_reader_init_file(&zip, source.file().string().c_str(), 0) != 0
                                   : mz_zip_reader_init_mem(&zip, source.bytes().data(), source.bytes().size(), 0) != 0;
    require(archive.open, "Invalid ZIP archive");
    auto count = mz_zip_reader_get_num_files(&zip);
    check(count > 0 && count <= 4096, "ZIP entry count exceeds limit");
    total = 0; std::set<std::string> names;
    std::vector<Entry> files;
    for (mz_uint i = 0; i < count; ++i) {
        mz_zip_archive_file_stat stat{};
        check(mz_zip_reader_file_stat(&zip, i, &stat) != 0, "Invalid ZIP entry");
        auto length = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        check(length > 1 && length <= 1024, "Invalid ZIP filename length");
        std::string name(length, '\0'); mz_zip_reader_get_filename(&zip, i, name.data(), length); name.resize(length - 1);
        try { name = safeName(name); } catch (const std::exception& e) { throw PermanentError(e.what()); }
        check(((stat.m_external_attr >> 16) & 0170000) != 0120000, "ZIP symlink rejected");
        check(names.insert(lower(name)).second, "Duplicate ZIP filename");
        check(!stat.m_is_encrypted && stat.m_uncomp_size <= 512ULL * 1024 * 1024, "Unsupported or oversized ZIP entry");
        total += stat.m_uncomp_size;
        check(total <= 1024ULL * 1024 * 1024, "ZIP expanded size exceeds limit");
        if (!stat.m_is_directory) files.push_back({i, fs::path(name).lexically_normal().generic_string(), stat.m_uncomp_size});
    }
    std::sort(files.begin(), files.end(), [](const Entry& a, const Entry& b) { return fs::path(a.name) < fs::path(b.name); });
    return files;
}
// Decompresses one entry, verifying its CRC; sink returns false when it cannot write.
template<class Sink> void readEntry(mz_zip_archive& zip, const Entry& entry, std::atomic_bool& cancel, Sink&& sink) {
    struct Context { Sink* sink; std::atomic_bool* cancel; uint64_t offset = 0; bool written = true; } context{&sink, &cancel};
    auto write = [](void* opaque, mz_uint64 offset, const void* data, size_t size) -> size_t {
        auto& ctx = *static_cast<Context*>(opaque);
        if (*ctx.cancel || offset != ctx.offset) return 0;
        ctx.offset += size;
        ctx.written = (*ctx.sink)(static_cast<const char*>(data), size);
        return ctx.written ? size : 0;
    };
    const bool ok = mz_zip_reader_extract_to_callback(&zip, entry.index, write, &context, 0) != 0;
    if (cancel) throw std::runtime_error("Cancelled");
    require(context.written, "Cannot write extracted map");
    check(ok, "ZIP CRC/extraction failed");
}
}
std::string extractMap(const Payload& archive, const fs::path& output, const std::string& expected,
                       uint64_t available, std::atomic_bool& cancel) {
    require(validHash(expected), "Invalid expected BeatSaver hash");
    require(!fs::exists(output), "Map staging path already exists");
    Archive source; uint64_t total = 0;
    const auto files = openArchive(source, archive, total);
    // Every file and folder also takes up to one block of its own.
    if (available < total + 4096ULL * (files.size() + 2)) throw Postponed(true, "Not enough free space for this map.");
    fs::create_directory(output);
    Sha1 tree;
    for (const auto& entry : files) {
        if (cancel) throw std::runtime_error("Cancelled");
        auto file = output / entry.name; fs::create_directories(file.parent_path());
        std::ofstream stream(file, std::ios::binary); require(bool(stream), "Cannot create extracted file");
        const auto header = std::to_string(entry.name.size()) + ":" + entry.name + ":" + std::to_string(entry.size) + ":";
        tree.add(header.data(), header.size());
        readEntry(source.zip, entry, cancel, [&](const char* data, size_t size) {
            stream.write(data, size); tree.add(data, size); return static_cast<bool>(stream);
        });
        stream.close(); require(bool(stream), "Extracted file flush failed"); storage::syncFile(file);
    }
    try {
        require(mapHash(output) == lower(expected), "Downloaded map hash differs from BeatSaver");
        std::string name; const auto info = readInfo(output, name);
        const auto cover = info.value("_coverImageFilename", info.value("coverImageFilename", std::string()));
        if (!cover.empty()) localFile(output, cover);
    } catch (const std::exception& e) { throw PermanentError(e.what()); }
    for (const auto& item : fs::recursive_directory_iterator(output)) if (item.is_directory()) storage::syncDirectory(item.path());
    storage::syncDirectory(output);
    return tree.finish();
}
}
