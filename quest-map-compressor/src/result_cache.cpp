#include "result_cache.hpp"
#include "storage.hpp"
#include "map_files.hpp"
#include <fstream>

namespace qmc {
namespace {
using Json=nlohmann::json;
Json profile(const Options& options) {
    return {{"codec",options.codec},{"bitrate",options.bitrateKbps},{"minimum_saving",options.minimumSaving},
        {"encoder_revision",1}};
}
Json read(const fs::path& file) {
    if(!fs::exists(file))return {{"schema",1},{"files",Json::object()}};
    if(fs::symlink_status(file).type()!=fs::file_type::regular || fs::file_size(file)>1024*1024)
        throw std::runtime_error("Invalid result cache file");
    std::ifstream in(file,std::ios::binary);auto data=Json::parse(in);
    if(data.at("schema")!=1||!data.at("files").is_object()||data.at("files").size()>128)
        throw std::runtime_error("Invalid result cache");
    return data;
}
}
std::optional<Json> cachedAudioResult(const fs::path& directory,const fs::path& audio,const Options& options,std::atomic_bool& cancel) {
    try {
        const auto data=read(directory/".qmc-results.json");const auto name=audio.lexically_relative(fs::canonical(directory)).generic_string();
        if(!data["files"].contains(name))return {};
        const auto& entry=data["files"][name];
        if(entry.at("profile")!=profile(options)||entry.at("bytes")!=fs::file_size(audio)||
           entry.at("stamp")!=fs::last_write_time(audio).time_since_epoch().count())return {};
        // Metadata-only matches must not hide a replaced/corrupted source with
        // preserved size and mtime. Read bytes, but do not decode/re-encode them.
        if(entry.at("sha256")!=audioFingerprint(audio,cancel))return {};
        auto row=entry.at("result");row["cached"]=true;return row;
    }catch(const std::exception&){if(cancel)throw;return {};}
}
void cacheAudioResult(const fs::path& directory,const fs::path& audio,const Options& options,const Json& result,std::atomic_bool& cancel,const std::string& fingerprint) {
    auto data=read(directory/".qmc-results.json");const auto name=audio.lexically_relative(fs::canonical(directory)).generic_string();
    if(data["files"].size()>=128&&!data["files"].contains(name))return;
    data["files"][name]={{"profile",profile(options)},{"bytes",fs::file_size(audio)},
        {"stamp",fs::last_write_time(audio).time_since_epoch().count()},
        {"sha256",fingerprint.empty()?audioFingerprint(audio,cancel):fingerprint},{"result",result}};
    storage::writeJson(directory/".qmc-results.json",data);
}
}
