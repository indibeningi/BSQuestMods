#include "restore.hpp"
#include "storage.hpp"
#include "map_files.hpp"
#include "work_error.hpp"
#include "map_codec.hpp"
#include <miniz.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>

namespace qmc {
namespace {
using Json = nlohmann::json;
constexpr std::uintmax_t jsonLimit = 128ULL * 1024 * 1024;
std::mutex metadataMutex;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
void checkpoint(std::atomic_bool* cancel) {
    if (cancel) backgroundCheckpoint(*cancel);
}
class Sha1 {
    std::array<std::uint32_t,5> state{0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0};
    std::array<unsigned char,64> buffer{};
    std::uint64_t bytes = 0;
    std::size_t used = 0;
    void block() {
        std::uint32_t w[80];
        for (int i=0;i<16;++i) w[i]=(std::uint32_t(buffer[i*4])<<24)|(std::uint32_t(buffer[i*4+1])<<16)|(std::uint32_t(buffer[i*4+2])<<8)|buffer[i*4+3];
        for (int i=16;i<80;++i) w[i]=std::rotl(w[i-3]^w[i-8]^w[i-14]^w[i-16],1);
        auto a=state[0],b=state[1],c=state[2],d=state[3],e=state[4];
        for (int i=0;i<80;++i) {
            std::uint32_t f,k;
            if (i<20) { f=(b&c)|(~b&d); k=0x5a827999; }
            else if(i<40) { f=b^c^d;k=0x6ed9eba1; }
            else if(i<60) { f=(b&c)|(b&d)|(c&d);k=0x8f1bbcdc; }
            else { f=b^c^d;k=0xca62c1d6; }
            auto t=std::rotl(a,5)+f+e+k+w[i];e=d;d=c;c=std::rotl(b,30);b=a;a=t;
        }
        state[0]+=a;state[1]+=b;state[2]+=c;state[3]+=d;state[4]+=e;
    }
public:
    void add(const void* data,std::size_t count) {
        auto* p=static_cast<const unsigned char*>(data);bytes+=count;
        while(count) {auto n=std::min(count,buffer.size()-used);std::copy_n(p,n,buffer.data()+used);p+=n;count-=n;used+=n;if(used==64){block();used=0;}}
    }
    std::string finish() {
        auto bits=bytes*8; unsigned char one=0x80,zero=0;add(&one,1);
        while(used!=56)add(&zero,1);
        unsigned char length[8];for(int i=0;i<8;++i)length[7-i]=static_cast<unsigned char>(bits>>(i*8));add(length,8);
        std::string result;constexpr char hex[]="0123456789abcdef";
        for(auto n:state)for(int i=7;i>=0;--i)result+=hex[(n>>(i*4))&15];
        return result;
    }
};
std::string lower(std::string value) {std::transform(value.begin(),value.end(),value.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});return value;}
bool validHash(const std::string& hash) {return hash.size()==40&&std::all_of(hash.begin(),hash.end(),[](unsigned char c){return std::isxdigit(c);});}
std::string readText(const fs::path& path,std::uintmax_t limit=jsonLimit) {
    require(fs::file_size(path)<=limit,"Metadata exceeds size limit");
    std::ifstream input(path,std::ios::binary);require(bool(input),"Cannot read metadata");
    std::string result((std::istreambuf_iterator<char>(input)),{});require(!input.bad(),"Metadata read failed");return result;
}
std::string safeName(const std::string& text,bool directory=false) {
    require(!text.empty()&&text.find('\\')==std::string::npos&&text.find(':')==std::string::npos&&text.find('\0')==std::string::npos,"Unsafe archive/map filename");
    fs::path path(text);require(!path.is_absolute()&&!path.has_root_name(),"Absolute archive/map filename");
    for(const auto& part:path)require(part!=".."&&part!=".","Archive/map path traversal");
    auto result=path.generic_string();if(directory&&result.ends_with('/'))result.pop_back();
    require(!result.empty(),"Empty archive filename");return result;
}
fs::path localFile(const fs::path& directory,const std::string& name) {
    auto base=fs::canonical(directory),path=fs::canonical(base/safeName(name));
    auto rel=path.lexically_relative(base);require(!rel.empty()&&*rel.begin()!=".."&&fs::is_regular_file(path),"Map reference escapes directory");return path;
}
std::string infoName(const fs::path& directory) {if(fs::exists(directory/"info.dat"))return "info.dat";require(fs::exists(directory/"Info.dat"),"Missing Info.dat");return "Info.dat";}
std::vector<std::string> hashNames(const Json& info,const std::string& name) {
    std::vector<std::string> names{name};
    if(info.contains("_songFilename")) {
        if(info.contains("_difficultyBeatmapSets"))for(const auto& set:info.at("_difficultyBeatmapSets"))
            for(const auto& diff:set.at("_difficultyBeatmaps"))names.push_back(safeName(diff.at("_beatmapFilename").get<std::string>()));
    } else {
        names.push_back(safeName(info.at("audio").at("audioDataFilename").get<std::string>()));
        for(const auto& diff:info.at("difficultyBeatmaps")) {
            names.push_back(safeName(diff.at("beatmapDataFilename").get<std::string>()));
            names.push_back(safeName(diff.at("lightshowDataFilename").get<std::string>()));
        }
    }
    return names;
}
void hashFile(Sha1& hash,const fs::path& path,std::atomic_bool* cancel) {
    require(fs::file_size(path)<=jsonLimit,"Map data exceeds size limit");
    // The map identity is defined over the original bytes.
    const auto bytes=codec::readMapFile(path,jsonLimit);checkpoint(cancel);hash.add(bytes.data(),bytes.size());
}
Json loadMetadata(const fs::path& directory) {
    auto path=directory/".qmc-originals.json";if(!fs::exists(path))return Json();
    auto data=Json::parse(readText(path,1024*1024));require(data.at("schema")==1&&data.at("files").is_object(),"Invalid original-audio metadata");
    require(validHash(data.at("map_hash").get<std::string>()),"Invalid original map hash");return data;
}
bool saveMetadata(const fs::path& directory,const Json& data) {
    return storage::writeJson(directory/".qmc-originals.json",data);
}
class Zip {
    mz_zip_archive zip{};
    std::map<std::string,mz_uint> names;
    void index() {
        try {
            const auto count=mz_zip_reader_get_num_files(&zip);require(count<=8192,"Too many ZIP entries");
            for(mz_uint i=0;i<count;++i){
                mz_zip_archive_file_stat stat{};require(mz_zip_reader_file_stat(&zip,i,&stat)!=0,"Invalid ZIP directory");
                const auto length=mz_zip_reader_get_filename(&zip,i,nullptr,0);require(length>1&&length<=1024,"ZIP filename exceeds limit");
                std::vector<char> filename(length);require(mz_zip_reader_get_filename(&zip,i,filename.data(),length)==length,"Invalid ZIP filename");
                auto name=safeName(std::string(filename.data(),length-1),stat.m_is_directory!=0);
                require(((stat.m_external_attr>>16)&0170000)!=0120000,"ZIP symlinks unsupported");require(names.emplace(name,i).second,"Duplicate ZIP filename");
            }
        } catch(...) {mz_zip_reader_end(&zip);throw;}
    }
public:
    // Background work pauses while the game loads audio. A song the game is
    // waiting for must not, or it would wait for itself.
    bool paced=true;
    // The bytes must outlive the reader.
    explicit Zip(std::span<const std::uint8_t> bytes) {
        require(mz_zip_reader_init_mem(&zip,bytes.data(),bytes.size(),0)!=0,"Cannot open downloaded ZIP");
        index();
    }
    ~Zip(){mz_zip_reader_end(&zip);}
    std::vector<std::string> named()const{std::vector<std::string> all;for(const auto& [name,index]:names)all.push_back(name);return all;}
    bool isFile(const std::string& name){return !mz_zip_reader_is_file_a_directory(&zip,names.at(name));}
    bool contains(const std::string& name)const{return names.contains(name);}
    std::uintmax_t size(const std::string& name){mz_zip_archive_file_stat stat{};require(names.contains(name)&&mz_zip_reader_file_stat(&zip,names.at(name),&stat)!=0&&!stat.m_is_directory,"Missing ZIP file");return stat.m_uncomp_size;}
    void stream(const std::string& name,std::uintmax_t limit,const std::function<void(const void*,std::size_t)>& write,std::atomic_bool& cancel) {
        require(size(name)<=limit,"Extracted file exceeds size limit");
        struct Context {const std::function<void(const void*,std::size_t)>* write;std::atomic_bool* cancel;bool paced;std::exception_ptr error;std::uint64_t offset=0;} context{&write,&cancel,paced,{}};
        auto callback=[](void* opaque,mz_uint64 offset,const void* bytes,size_t count)->size_t {auto& c=*static_cast<Context*>(opaque);try{require(offset==c.offset,"Unexpected ZIP write offset");if(c.paced)backgroundCheckpoint(*c.cancel);else require(!*c.cancel,"ZIP extraction cancelled");(*c.write)(bytes,count);c.offset+=count;return count;}catch(...){c.error=std::current_exception();return 0;}};
        const bool ok=mz_zip_reader_extract_to_callback(&zip,names.at(name),callback,&context,0)!=0;if(context.error)std::rethrow_exception(context.error);require(ok&&context.offset==size(name),"ZIP CRC or extraction verification failed");
    }
    std::string text(const std::string& name,std::atomic_bool& cancel){std::string result;stream(name,4*1024*1024,[&](const void* p,std::size_t n){result.append(static_cast<const char*>(p),n);},cancel);return result;}
    std::string hash(std::atomic_bool& cancel) {
        const auto name=contains("info.dat")?"info.dat":"Info.dat";auto info=Json::parse(text(name,cancel));Sha1 sha;
        for(const auto& file:hashNames(info,name))stream(file,jsonLimit,[&](const void* p,std::size_t n){sha.add(p,n);},cancel);return sha.finish();
    }
};
}

std::vector<fs::path> mapDataFiles(const fs::path& directory) {
    const auto name=infoName(directory);const auto info=Json::parse(readText(directory/name));
    std::vector<fs::path> files;std::set<fs::path> seen;
    for(const auto& file:hashNames(info,name)) {
        if(file==name)continue;
        const auto path=localFile(directory,file);
        if(seen.insert(path).second)files.push_back(path);
    }
    return files;
}
std::vector<std::uint8_t> songFromZip(std::span<const std::uint8_t> archive,const std::string& hash,std::size_t maximumBytes) {
    std::atomic_bool running{false};
    Zip zip(archive);zip.paced=false;require(zip.hash(running)==lower(hash),"Downloaded map hash does not match the installed version");
    const auto info=Json::parse(zip.text(zip.contains("info.dat")?"info.dat":"Info.dat",running));
    const auto name=safeName(info.contains("_songFilename")?info.at("_songFilename").get<std::string>():info.at("audio").at("songFilename").get<std::string>());
    const auto size=zip.size(name);require(size>0&&size<=maximumBytes,"Downloaded song exceeds size limit");
    std::vector<std::uint8_t> song;song.reserve(static_cast<std::size_t>(size));
    zip.stream(name,maximumBytes,[&](const void* data,std::size_t count){const auto* p=static_cast<const std::uint8_t*>(data);song.insert(song.end(),p,p+count);},running);
    return song;
}
std::vector<std::uint8_t> matchingFile(std::span<const std::uint8_t> archive,std::uintmax_t size,const std::string& sha256,std::atomic_bool& cancel) {
    require(size<=256ULL*1024*1024,"Noted song exceeds size limit");Zip zip(archive);
    for(const auto& name:zip.named()) {
        if(!zip.isFile(name)||zip.size(name)!=size)continue;
        std::vector<std::uint8_t> bytes;bytes.reserve(static_cast<std::size_t>(size));
        zip.stream(name,size,[&](const void* data,std::size_t count){const auto* p=static_cast<const std::uint8_t*>(data);bytes.insert(bytes.end(),p,p+count);},cancel);
        if(bytesFingerprint(bytes)==sha256)return bytes;
    }
    return {};
}
std::map<std::string,std::vector<std::uint8_t>> filesFromZip(std::span<const std::uint8_t> archive,const std::string& hash,const std::vector<std::string>& names,std::atomic_bool& cancel,std::size_t maximumBytes) {
    Zip zip(archive);if(zip.hash(cancel)!=lower(hash))throw NotPublished("BeatSaver offers something else under this version");
    std::map<std::string,std::vector<std::uint8_t>> files;
    for(const auto& name:names) {
        if(name.empty()||!zip.contains(safeName(name)))continue;
        const auto size=zip.size(name);require(size<=maximumBytes,"Downloaded file exceeds size limit");
        std::vector<std::uint8_t> bytes;bytes.reserve(static_cast<std::size_t>(size));
        zip.stream(name,maximumBytes,[&](const void* data,std::size_t count){const auto* p=static_cast<const std::uint8_t*>(data);bytes.insert(bytes.end(),p,p+count);},cancel);
        files.emplace(name,std::move(bytes));
    }
    return files;
}
std::string mapHash(const fs::path& directory,std::atomic_bool* cancel) {
    checkpoint(cancel);const auto name=infoName(directory);const auto info=Json::parse(readText(directory/name));Sha1 sha;
    for(const auto& file:hashNames(info,name))hashFile(sha,localFile(directory,file),cancel);return sha.finish();
}
namespace {
void saveOriginal(const fs::path& directory,const std::string& name,const AudioInfo& info,std::uintmax_t bytes,const std::string& fingerprint,std::atomic_bool* cancel) {
    require(info.codec=="vorbis"&&info.previousTarget==0,"Original metadata requires untouched Vorbis");
    const auto hash=mapHash(directory,cancel);std::lock_guard lock(metadataMutex);auto data=loadMetadata(directory);
    // Notes about another version of the map say nothing about this one.
    if(data.is_null()||lower(data.at("map_hash").get<std::string>())!=hash)data={{"schema",1},{"map_hash",hash},{"files",Json::object()}};
    if(data["files"].contains(name)&&data["files"][name].value("original_sha256",std::string())==fingerprint)return;
    data["files"][name]={{"original_bytes",bytes},{"original_sha256",fingerprint},
        {"codec",info.codec},{"samples",info.samples},{"sample_rate",info.sampleRate},{"channels",info.channels}};
    saveMetadata(directory,data);
}
}
void recordOriginalAudio(const fs::path& directory,const fs::path& audio,std::uintmax_t bytes,std::atomic_bool* cancel,const std::string& knownFingerprint) {
    const auto base=fs::canonical(directory),file=fs::canonical(audio);auto relative=file.lexically_relative(base);require(!relative.empty()&&*relative.begin()!="..","Audio escapes map directory");
    std::atomic_bool running{false};auto& token=cancel?*cancel:running;
    const auto info=inspect(file,false,cancel);
    require(fs::file_size(file)==bytes,"Original size changed before recording metadata");
    saveOriginal(base,relative.generic_string(),info,bytes,knownFingerprint.empty()?audioFingerprint(file,token):knownFingerprint,cancel);
}
void recordOriginalAudio(const fs::path& directory,const std::string& name,const AudioInfo& info,std::span<const std::uint8_t> original,std::atomic_bool* cancel) {
    saveOriginal(fs::canonical(directory),name,info,original.size(),bytesFingerprint(original),cancel);
}

Json originalNotes(const fs::path& directory) {
    std::lock_guard lock(metadataMutex);return loadMetadata(directory);
}
Json originalRecord(const fs::path& directory,const std::string& name,std::atomic_bool* cancel) {
    const auto base=fs::canonical(directory);Json data;{std::lock_guard lock(metadataMutex);data=loadMetadata(base);}
    if(data.is_null()||!data["files"].contains(name))return Json();
    require(lower(data.at("map_hash").get<std::string>())==mapHash(base,cancel),"Map has changed since compression; original version cannot be verified");
    return data["files"][name];
}
void forgetOriginalAudio(const fs::path& directory,const std::string& name) {
    const auto base=fs::canonical(directory);std::lock_guard lock(metadataMutex);auto data=loadMetadata(base);
    if(data.is_null()||!data["files"].erase(name))return;
    if(data["files"].empty())fs::remove(base/".qmc-originals.json");else saveMetadata(base,data);
    storage::syncDirectory(base);
}
}
