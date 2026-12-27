#include "restore.hpp"
#include "work_error.hpp"
#include "restore_library.hpp"
#include "virtual_map.hpp"
#include "virtual_library.hpp"
#include <miniz.h>
#include <vorbis/vorbisenc.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iostream>
#include <map>
#include <thread>

namespace {
using namespace qmc;
using Json=nlohmann::json;
void check(bool value,const std::string& message){if(!value)throw std::runtime_error(message);}
void write(const fs::path& path,const std::string& text){std::ofstream out(path,std::ios::binary);out<<text;out.close();check(bool(out),"fixture write failed");}
std::string bytes(const fs::path& path){std::ifstream in(path,std::ios::binary);return std::string(std::istreambuf_iterator<char>(in),{});}
struct Folder {
    fs::path path=fs::temp_directory_path()/("qmc-restore-tests-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Folder(){fs::create_directories(path);}~Folder(){std::error_code error;fs::remove_all(path,error);}
};
void vorbisFixture(const fs::path& path){
    vorbis_info info;vorbis_info_init(&info);check(vorbis_encode_init_vbr(&info,2,48000,.8f)==0,"Vorbis fixture init");
    vorbis_comment comment;vorbis_comment_init(&comment);vorbis_dsp_state dsp;vorbis_analysis_init(&dsp,&info);vorbis_block block;vorbis_block_init(&dsp,&block);ogg_stream_state stream;ogg_stream_init(&stream,789);
    std::ofstream output(path,std::ios::binary);ogg_page page;auto pageWrite=[&]{output.write(reinterpret_cast<char*>(page.header),page.header_len);output.write(reinterpret_cast<char*>(page.body),page.body_len);};
    ogg_packet a,b,c;vorbis_analysis_headerout(&dsp,&comment,&a,&b,&c);for(auto* packet:{&a,&b,&c})ogg_stream_packetin(&stream,packet);while(ogg_stream_flush(&stream,&page))pageWrite();
    std::uint32_t random=1;const int length=48000*2+19;
    for(int offset=0;offset<=length;){auto count=std::min(1024,length-offset);if(count){auto** pcm=vorbis_analysis_buffer(&dsp,count);for(int ch=0;ch<2;++ch)for(int i=0;i<count;++i){random=1664525*random+1013904223;pcm[ch][i]=(float(random>>8)/16777216.f-.5f)*.8f;}}
        vorbis_analysis_wrote(&dsp,count);while(vorbis_analysis_blockout(&dsp,&block)==1){vorbis_analysis(&block,nullptr);vorbis_bitrate_addblock(&block);ogg_packet packet;while(vorbis_bitrate_flushpacket(&dsp,&packet)){ogg_stream_packetin(&stream,&packet);while(ogg_stream_pageout(&stream,&page))pageWrite();}}if(!count)break;offset+=count;}
    while(ogg_stream_flush(&stream,&page))pageWrite();ogg_stream_clear(&stream);vorbis_block_clear(&block);vorbis_dsp_clear(&dsp);vorbis_comment_clear(&comment);vorbis_info_clear(&info);
}
void archive(const fs::path& source,const fs::path& zip,const std::string& extra={}){
    mz_zip_archive writer{};check(mz_zip_writer_init_file(&writer,zip.string().c_str(),0)!=0,"ZIP fixture init");
    for(const auto& entry:fs::directory_iterator(source))if(entry.is_regular_file())check(mz_zip_writer_add_file(&writer,entry.path().filename().string().c_str(),entry.path().string().c_str(),nullptr,0,MZ_NO_COMPRESSION)!=0,"ZIP fixture add");
    if(!extra.empty())check(mz_zip_writer_add_mem(&writer,extra.c_str(),"unsafe",6,MZ_NO_COMPRESSION)!=0,"ZIP fixture malicious add");
    check(mz_zip_writer_finalize_archive(&writer)!=0,"ZIP fixture finalize");mz_zip_writer_end(&writer);
}
std::vector<std::uint8_t> blob(const fs::path& path){const auto text=bytes(path);return {text.begin(),text.end()};}
// BeatSaver offering one version. Anything else is a 404.
virtualmap::Fetch transport(const fs::path& zip,const std::string& hash,std::atomic_uint* transfers=nullptr){
    return [=,content=blob(zip)](const std::string& url,std::size_t maximum,std::atomic_bool& cancel)->std::vector<std::uint8_t>{
        backgroundCheckpoint(cancel);
        if(url=="https://api.beatsaver.com/maps/hash/"+hash){const auto text=Json{{"versions",Json::array({{{"hash",hash},{"downloadURL",virtualmap::songZipUrl(hash)}}})}}.dump();return {text.begin(),text.end()};}
        if(url!=virtualmap::songZipUrl(hash))return {};
        if(content.size()>maximum)throw TooLarge("too large");
        if(transfers)++*transfers;
        return content;
    };
}
const virtualmap::Fetch nothing=[](const std::string&,std::size_t,std::atomic_bool&){return std::vector<std::uint8_t>();};
void install(const fs::path& source,const fs::path& compressed,const fs::path& destination,bool metadata=true){
    fs::create_directories(destination);fs::copy(source,destination,fs::copy_options::recursive|fs::copy_options::overwrite_existing);
    if(metadata)recordOriginalAudio(destination,destination/"song.egg",fs::file_size(destination/"song.egg"));
    fs::copy_file(compressed,destination/"song.egg",fs::copy_options::overwrite_existing);
}
void realMap(const fs::path& source,const fs::path& zip,const std::string& hash){
    check(mapHash(source)==hash,"Real map hash differs from BeatSaver");Folder folder;const auto map=folder.path/"map";fs::copy(source,map,fs::copy_options::recursive);
    std::map<std::string,std::string> originals;for(const auto& entry:fs::recursive_directory_iterator(map))if(entry.is_regular_file())originals[entry.path().lexically_relative(map).generic_string()]=bytes(entry.path());
    auto audio=songAudioPath(map);auto before=fs::file_size(audio);recordOriginalAudio(map,audio,before);std::atomic_bool cancel{false};encodeOpus(audio,folder.path/"opus.egg",128,cancel);fs::copy_file(folder.path/"opus.egg",audio,fs::copy_options::overwrite_existing);
    auto result=restoreLibraries({map},{},transport(zip,hash),cancel);check(result["errors"]==0&&result["restored_audio"]==1&&result["safe_to_uninstall"]==true,"Real map restoration failed");
    for(const auto& [name,original]:originals)check(bytes(map/name)==original,"Real map changed after round trip");check(!fs::exists(map/".qmc-originals.json"),"Real map metadata was not cleared");
    std::cout<<"Real BeatSaver map verified: "<<hash<<"; original files restored byte for byte\n";
}
}
int main(int argc,char** argv){
    try{
        if(argc==3&&std::string(argv[1])=="--map-hash"){std::cout<<mapHash(argv[2])<<'\n';return 0;}
        if(argc==5&&std::string(argv[1])=="--real-map"){realMap(argv[2],argv[3],argv[4]);return 0;}
        Folder folder;const auto hashDir=folder.path/"hash";fs::create_directory(hashDir);
        write(hashDir/"Info.dat",R"({"_songFilename":"song.egg"})");check(mapHash(hashDir)=="a9bf19d1d787793f0a1d167a5b07054d9b2f6299","SHA1 Info-only known vector");
        const std::string v2=R"({"_songFilename":"song.egg","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"a.dat"},{"_beatmapFilename":"a.dat"}]}]})";
        write(hashDir/"Info.dat",v2);write(hashDir/"a.dat","abc");check(mapHash(hashDir)=="6afd462da7e29f61956a114a5c7cb87b9bcd5ef6","V2 hash order and duplicate references");
        const std::string v4=R"({"audio":{"songFilename":"song.egg","audioDataFilename":"AudioData.dat"},"difficultyBeatmaps":[{"beatmapDataFilename":"a.dat","lightshowDataFilename":"lights.dat"},{"beatmapDataFilename":"a.dat","lightshowDataFilename":"lights.dat"}]})";
        write(hashDir/"Info.dat",v4);write(hashDir/"AudioData.dat","audio");write(hashDir/"lights.dat","light");check(mapHash(hashDir)=="0fea83444e8844ee6468defe1f1a95db8983be8a","V4 hash order and duplicate references");
        const auto original=folder.path/"original";fs::create_directory(original);write(original/"Info.dat",v2);write(original/"a.dat","abc");vorbisFixture(original/"song.egg");write(original/"cover.png","cover bytes");
        const auto hash=mapHash(original),song=bytes(original/"song.egg"),info=bytes(original/"Info.dat");const auto zip=folder.path/"original.zip";archive(original,zip);std::atomic_bool cancel{false};encodeOpus(original/"song.egg",folder.path/"compressed.egg",128,cancel);
        const auto compressed=bytes(folder.path/"compressed.egg");const auto server=transport(zip,hash);
        RestoreOptions options;options.workers=1;const auto maps=folder.path/"maps";
        const auto exact=[&](const fs::path& map){for(const auto* name:{"song.egg","Info.dat","a.dat","cover.png"})if(bytes(map/name)!=bytes(original/name))return false;
            for(const auto& entry:fs::directory_iterator(map))if(entry.path().filename().string().find("qmc-")!=std::string::npos)return false;return true;};
        for(int i=0;i<3;++i)install(original,folder.path/"compressed.egg",maps/std::to_string(i),i!=2);
        const auto saved=bytes(maps/"0/.qmc-originals.json");
        bool rejected=false;try{recordOriginalAudio(maps/"0",maps/"0/song.egg",fs::file_size(maps/"0/song.egg"));}catch(...){rejected=true;}
        check(rejected&&bytes(maps/"0/.qmc-originals.json")==saved,"A compressed copy was noted as an original");

        // Stopping keeps what is done; asking again finishes the rest only.
        std::atomic_uint transfers{0};const auto counted=transport(zip,hash,&transfers);
        auto partial=restoreLibraries({maps},options,[&](const std::string& url,std::size_t maximum,std::atomic_bool& stop){if(transfers==1)cancel=true;return counted(url,maximum,stop);},cancel);
        check(partial["cancelled"]==true&&partial["restored_audio"]==1&&partial["safe_to_uninstall"]==false&&partial["needs_mod"]==2,"Cancellation did not retain progressive restoration");
        check(exact(maps/"0")&&bytes(maps/"1/song.egg")==compressed&&bytes(maps/"2/song.egg")==compressed,"Cancellation modified uncommitted audio");
        cancel=false;transfers=0;options.workers=4;auto retry=restoreLibraries({maps},options,counted,cancel);
        check(retry["errors"]==0&&retry["restored_audio"]==2&&transfers==2&&retry["safe_to_uninstall"]==true,"Resume did not skip completed audio or restore legacy Opus");
        for(int i=0;i<3;++i)check(exact(maps/std::to_string(i)),"Restore was not byte exact");
        transfers=0;auto repeated=restoreLibraries({maps},options,counted,cancel);check(repeated["maps"]==0&&transfers==0&&repeated["safe_to_uninstall"]==true,"Restored originals re-downloaded");

        // Many at once, and what an interrupted 0.8 left behind.
        const auto many=folder.path/"many";for(int i=0;i<16;++i)install(original,folder.path/"compressed.egg",many/std::to_string(i));
        write(many/"3/song.egg.qmc-tmp","half");write(many/"3/song.egg.qmc-txn.json","{broken");write(many/"4/.qmc-restore.json",R"({"owner":"QuestMapCompressor"})");write(many/"4/.qmc-restore-00-original.zip","half");
        ProgressBoard board;options.board=&board;std::atomic_uint active{0},peak{0};
        auto parallel=restoreLibraries({many},options,[&](const std::string& url,std::size_t maximum,std::atomic_bool& stop){const auto now=++active;auto seen=peak.load();while(now>seen&&!peak.compare_exchange_weak(seen,now)){}std::this_thread::sleep_for(std::chrono::milliseconds(15));auto result=server(url,maximum,stop);--active;return result;},cancel);
        check(parallel["restored_audio"]==16&&parallel["errors"]==0&&peak>1&&peak<=4,"Parallel restore");for(int i=0;i<16;++i)check(exact(many/std::to_string(i)),"Parallel restore was not byte exact");
        check(board.snapshot(5).finished==16&&board.snapshot(5).running==0,"Restore board");options.board=nullptr;

        const auto failure=folder.path/"failure";install(original,folder.path/"compressed.egg",failure);const auto intact=[&]{return bytes(failure/"song.egg")==compressed&&fs::exists(failure/".qmc-originals.json")&&!fs::exists(failure/"song.egg.qmc-tmp");};
        // Without room nothing is downloaded, and it is tried again later.
        auto low=options;low.availableSpace=[](const fs::path&){return 4096;};transfers=0;auto disk=restoreLibraries({failure},low,counted,cancel);
        check(disk["low_disk"]==true&&disk["retry_pending"]==true&&disk["needs_mod"]==1&&transfers==0&&intact(),"Disk-full failure consumed compressed original");
        // Room for one song at a time: the workers take turns.
        const auto constrained=folder.path/"constrained";for(int i=0;i<6;++i)install(original,folder.path/"compressed.egg",constrained/std::to_string(i));
        auto bounded=options;bounded.reserveBytes=1024;const auto room=1024+song.size()+info.size()+4096;bounded.availableSpace=[&](const fs::path&){return room;};
        auto turns=restoreLibraries({constrained},bounded,server,cancel);check(turns["low_disk"]==false&&turns["restored_audio"]==6&&turns["errors"]==0,"Low-space jobs were lost instead of taking turns");
        // The disk fills up while downloading.
        std::atomic_bool arrived{false};auto filling=options;filling.reserveBytes=1024;filling.availableSpace=[&](const fs::path&){return arrived?std::uintmax_t(2048):std::uintmax_t(1<<30);};
        auto full=restoreLibraries({failure},filling,[&](const std::string& url,std::size_t maximum,std::atomic_bool& stop){arrived=true;return server(url,maximum,stop);},cancel);
        check(full["low_disk"]==true&&full["retry_pending"]==true&&intact(),"Disk exhaustion modified the song");

        // Nothing but the exact original is accepted. A damaged ZIP says nothing
        // about the original, so the song is not given up for it.
        const auto wrong=folder.path/"wrong";fs::copy(original,wrong,fs::copy_options::recursive);write(wrong/"cover.png",std::string(20,'x'));
        const auto unsafeZip=folder.path/"unsafe.zip";archive(original,unsafeZip,"../escape");auto unsafe=restoreLibraries({failure},options,transport(unsafeZip,hash),cancel);
        check(unsafe["errors"]==1&&unsafe["needs_mod"]==1&&intact()&&!fs::exists(folder.path/"escape"),"ZIP traversal was accepted");
        auto corrupt=bytes(zip);auto at=corrupt.find("OggS");check(at!=std::string::npos,"Cannot find fixture ZIP audio");corrupt[at+64]^=1;const auto crcZip=folder.path/"crc.zip";write(crcZip,corrupt);
        auto crc=restoreLibraries({failure},options,transport(crcZip,hash),cancel);check(crc["errors"]==1&&intact(),"ZIP CRC failure replaced compressed original");
        auto hostile=restoreLibraries({failure},options,[&](const std::string& url,std::size_t,std::atomic_bool&)->std::vector<std::uint8_t>{check(url.starts_with("https://r2cdn.beatsaver.com/")||url.starts_with("https://api.beatsaver.com/"),"Untrusted download host was contacted");if(url.starts_with("https://r2cdn."))return {};const auto text=Json{{"versions",Json::array({{{"hash",hash},{"downloadURL","http://evil.invalid/map.zip"}}})}}.dump();return {text.begin(),text.end()};},cancel);
        check(hostile["restored_audio"]==0,"Untrusted download host was accepted");

        // Gone from BeatSaver: the song becomes one every game plays, same length.
        const auto gone=folder.path/"gone";install(original,folder.path/"compressed.egg",gone);
        auto converted=restoreLibraries({gone},options,nothing,cancel);const auto playable=inspect(gone/"song.egg",true),opus=inspectOpus(folder.path/"compressed.egg");
        check(converted["transcoded"]==1&&converted["errors"]==0&&converted["safe_to_uninstall"]==true&&converted["retry_pending"]==false,"Unavailable original left the map depending on the mod");
        check(playable.codec=="vorbis"&&playable.samples==opus.samples&&playable.channels==2&&playable.previousTarget==192&&mapHash(gone)==hash,"Converted song differs in length");
        // It is neither compressed again from that copy nor forgotten: if the
        // map comes back, so does its original.
        Options compress;compress.apply=true;const auto once=bytes(gone/"song.egg");run(gone,compress,cancel);check(bytes(gone/"song.egg")==once,"Compressed a copy again");
        auto returned=restoreLibraries({gone},options,server,cancel);check(returned["restored_audio"]==1&&exact(gone),"Original not taken when it was available again");
        // Compressing, restoring and compressing again ends where it started.
        auto again=run(gone,compress,cancel);check(again["converted_audio"]==1&&isOpus(gone/"song.egg"),"Cannot compress again after restoring");
        restoreLibraries({gone},options,server,cancel);check(exact(gone),"Second restore");

        // An update that kept the song: the noted hash proves it is the same one,
        // whatever its name is now. Restoring and compressing again both use it.
        const auto newer=folder.path/"newer";fs::copy(original,newer,fs::copy_options::recursive);write(newer/"a.dat","another difficulty");fs::rename(newer/"song.egg",newer/"renamed.egg");
        const auto newerZip=folder.path/"newer.zip";archive(newer,newerZip);const auto newerHash=std::string(40,'b');
        const virtualmap::Fetch updated=[&,content=blob(newerZip)](const std::string& url,std::size_t,std::atomic_bool&)->std::vector<std::uint8_t>{
            if(url=="https://api.beatsaver.com/maps/hash/"+hash){const auto text=Json{{"versions",Json::array({{{"hash",newerHash},{"downloadURL",virtualmap::songZipUrl(newerHash)}}})}}.dump();return {text.begin(),text.end()};}
            return url==virtualmap::songZipUrl(newerHash)?content:std::vector<std::uint8_t>();};
        const auto behind=folder.path/"updated/behind";install(original,folder.path/"compressed.egg",behind);std::atomic_bool running{false};
        virtualmap::Conversion conversion{virtualmap::Mode::local,{},{}};conversion.audio.bitrateKbps=96;virtualmap::Ledger ledger(folder.path/"ledger.json");ledger.beginFullPass();
        auto lowered=virtualmap::keepConverted({behind.parent_path()},ledger,conversion,updated,running,{},std::chrono::seconds(0));
        check(lowered["converted"]==1&&lowered["not_published"]==0&&inspectOpus(behind/"song.egg").previousTarget==96,"New bitrate did not find the song in a newer version: "+lowered.dump());
        auto found=restoreLibraries({behind},options,updated,cancel);check(found["restored_audio"]==1&&found["transcoded"]==0&&exact(behind),"Song not taken from a newer version");
        install(original,folder.path/"compressed.egg",folder.path/"unnoted",false);auto unproven=restoreLibraries({folder.path/"unnoted"},options,updated,cancel);
        check(unproven["restored_audio"]==0&&unproven["transcoded"]==1,"Took a song from another version without proof");

        // A streamed map whose version is gone cannot be recovered, and says so.
        const auto streamed=folder.path/"streamed";fs::copy(original,streamed,fs::copy_options::recursive);virtualmap::removeSong(streamed,hash,cancel);
        auto lost=restoreLibraries({streamed},options,nothing,cancel);check(lost["lost"]==1&&lost["safe_to_uninstall"]==false&&lost["retry_pending"]==false&&virtualmap::readMarker(streamed/"song.egg").has_value(),"Lost song not reported");
        check(restoreLibraries({streamed},options,server,cancel)["restored_audio"]==1&&exact(streamed),"Streamed song not restored");

        // Without Internet it gives up soon and keeps the request.
        const auto away=folder.path/"away";for(int i=0;i<9;++i)install(original,folder.path/"compressed.egg",away/std::to_string(i));
        std::atomic_uint asked{0};auto offline=restoreLibraries({away},options,[&](const std::string&,std::size_t,std::atomic_bool&)->std::vector<std::uint8_t>{++asked;throw RetryableError(WorkFailure::network,"offline");},cancel);
        check(offline["offline"]==true&&offline["retry_pending"]==true&&asked<=6&&offline["needs_mod"]==9,"Every download waited for its own timeout");

        // One broken map must not keep a restore pending for ever.
        const auto broken=folder.path/"broken";fs::create_directories(broken/"bad");write(broken/"bad/Info.dat","{invalid");install(original,folder.path/"compressed.egg",broken/"good");
        auto mixed=restoreLibraries({broken},options,server,cancel);check(mixed["retry_pending"]==false&&mixed["restored_audio"]==1&&exact(broken/"good"),"A broken map kept the restore pending");
        const auto noSong=broken/"silent";install(original,folder.path/"compressed.egg",noSong);virtualmap::compressData(noSong,cancel);write(noSong/"a.dat",std::string(5000,'a'));virtualmap::compressData(noSong,cancel);fs::remove(noSong/"song.egg");
        mixed=restoreLibraries({broken},options,server,cancel);check(mixed["retry_pending"]==false&&mixed["errors"]==1&&mixed["safe_to_uninstall"]==true&&bytes(noSong/"a.dat")==std::string(5000,'a'),"A map without its song");

        // A map that closes the game is left for the end of the story.
        const auto guarded=folder.path/"guarded";install(original,folder.path/"compressed.egg",guarded/"a");install(original,folder.path/"compressed.egg",guarded/"b");
        for(int i=0;i<virtualmap::CrashGuard::limit;++i){virtualmap::CrashGuard guard(folder.path/"guard.json");guard.enter(guarded/"b");}
        virtualmap::CrashGuard guard(folder.path/"guard.json");options.guard=&guard;auto skipped=restoreLibraries({guarded},options,server,cancel);
        check(skipped["crash_skipped"]==1&&skipped["restored_audio"]==1&&exact(guarded/"a")&&isOpus(guarded/"b/song.egg")&&skipped["safe_to_uninstall"]==false,"Crashing map not skipped");
        guard.forget();check(restoreLibraries({guarded},options,server,cancel)["safe_to_uninstall"]==true,"Forgotten map not restored");
        std::cout<<"Restoration tests passed: exact originals, parallel, cancellation/resume, low disk, rejection, unavailable originals, offline, broken and crashing maps\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
