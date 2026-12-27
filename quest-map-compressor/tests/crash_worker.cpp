#include "compressor.hpp"
#include "map_files.hpp"
#include "restore_library.hpp"
#include "storage.hpp"
#include "virtual_library.hpp"
#include "restore.hpp"
#include "map_codec.hpp"
#include <miniz.h>
#include <vorbis/vorbisenc.h>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#ifndef QMC_CRASH_TESTING
#error Crash worker must link the isolated fault-enabled test library only
#endif
namespace {
void check(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
void fixture(const qmc::fs::path& directory) {
    qmc::fs::create_directories(directory);
    vorbis_info info;vorbis_info_init(&info);
    check(vorbis_encode_init_vbr(&info,2,48000,.9f)==0,"Cannot create crash audio fixture");
    vorbis_comment comment;vorbis_comment_init(&comment);
    vorbis_dsp_state dsp;check(vorbis_analysis_init(&dsp,&info)==0,"Cannot create fixture DSP");
    vorbis_block block;check(vorbis_block_init(&dsp,&block)==0,"Cannot create fixture block");
    ogg_stream_state stream;check(ogg_stream_init(&stream,314159)==0,"Cannot create fixture Ogg stream");
    std::ofstream audio(directory/"song.egg",std::ios::binary);check(bool(audio),"Cannot create fixture file");
    ogg_page page{};
    auto write=[&]{audio.write(reinterpret_cast<char*>(page.header),page.header_len);audio.write(reinterpret_cast<char*>(page.body),page.body_len);check(bool(audio),"Cannot write fixture Ogg page");};
    ogg_packet h1{},h2{},h3{};vorbis_analysis_headerout(&dsp,&comment,&h1,&h2,&h3);
    for(auto* packet:{&h1,&h2,&h3})ogg_stream_packetin(&stream,packet);
    while(ogg_stream_flush(&stream,&page))write();
    std::uint32_t random=123456789;
    constexpr int frames=48000*5+17;
    for(int offset=0;offset<=frames;) {
        const auto count=std::min(1024,frames-offset);
        if(count) {
            auto** pcm=vorbis_analysis_buffer(&dsp,count);
            for(int channel=0;channel<2;++channel)for(int i=0;i<count;++i) {
                random=1664525U*random+1013904223U;
                pcm[channel][i]=(float(random>>8)/16777216.f-.5f)*.8f;
            }
        }
        vorbis_analysis_wrote(&dsp,count);
        while(vorbis_analysis_blockout(&dsp,&block)==1) {
            vorbis_analysis(&block,nullptr);vorbis_bitrate_addblock(&block);ogg_packet packet{};
            while(vorbis_bitrate_flushpacket(&dsp,&packet)) {
                ogg_stream_packetin(&stream,&packet);while(ogg_stream_pageout(&stream,&page))write();
            }
        }
        if(!count)break;offset+=count;
    }
    while(ogg_stream_flush(&stream,&page))write();audio.close();check(bool(audio),"Cannot finish fixture file");
    ogg_stream_clear(&stream);vorbis_block_clear(&block);vorbis_dsp_clear(&dsp);vorbis_comment_clear(&comment);vorbis_info_clear(&info);
    qmc::storage::syncFile(directory/"song.egg");
    {std::ofstream out(directory/"Info.dat");out<<R"({
  "_version": "2.0.0", "_songName": "Crash safety fixture", "_songFilename": "song.egg",
  "_difficultyBeatmapSets": [{"_beatmapCharacteristicName":"Standard","_difficultyBeatmaps":[{"_difficulty":"Expert","_beatmapFilename":"Expert.dat"}]}]
})";out.close();check(bool(out),"Cannot finish fixture Info.dat");}
    {std::ofstream out(directory/"Expert.dat");out<<"{ \"_version\" : \"2.0.0\", \"_notes\" : [] }\n";out.close();check(bool(out),"Cannot finish fixture beatmap");}
}
std::string slurp(const qmc::fs::path& path) {
    std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};
}
// A map with everything a conversion rewrites: data, a large cover and a song.
void mapFixture(const qmc::fs::path& directory) {
    fixture(directory);
    std::string notes="{\"_version\":\"2.0.0\",\"_notes\":[";
    for(int i=0;i<400;++i)notes+=(i?",":"")+std::string("{\"_time\":")+std::to_string(i)+"}";
    std::ofstream(directory/"Expert.dat",std::ios::binary)<<notes<<"]}";
    std::ofstream(directory/"cover.png",std::ios::binary)<<std::string(100000,'c');
    std::ofstream(directory/"Info.dat",std::ios::binary)<<R"({"_songFilename":"song.egg","_coverImageFilename":"cover.png","_difficultyBeatmapSets":[{"_difficultyBeatmaps":[{"_beatmapFilename":"Expert.dat"}]}]})";
}
// Publishes exactly the version in `original`.
qmc::virtualmap::Fetch serve(const qmc::fs::path& original) {
    const auto hash=qmc::mapHash(original);
    mz_zip_archive writer{};check(mz_zip_writer_init_heap(&writer,0,0),"ZIP init");
    for(const auto& entry:qmc::fs::directory_iterator(original)) {
        const auto content=slurp(entry.path());const auto name=entry.path().filename().string();
        check(mz_zip_writer_add_mem(&writer,name.c_str(),content.data(),content.size(),MZ_DEFAULT_LEVEL),"ZIP add");
    }
    void* data=nullptr;std::size_t size=0;check(mz_zip_writer_finalize_heap_archive(&writer,&data,&size),"ZIP finalize");
    std::vector<std::uint8_t> zip(static_cast<std::uint8_t*>(data),static_cast<std::uint8_t*>(data)+size);
    mz_free(data);mz_zip_writer_end(&writer);
    return [hash,zip](const std::string& url,std::size_t,std::atomic_bool&)->std::vector<std::uint8_t> {
        if(url.find("/maps/hash/")==std::string::npos)return zip;
        const auto text=nlohmann::json{{"versions",{{{"hash",hash},{"downloadURL",qmc::virtualmap::songZipUrl(hash)}}}}}.dump();
        return {text.begin(),text.end()};
    };
}
// What the game would find: the version hash and what each file holds.
nlohmann::json state(const qmc::fs::path& map,const qmc::fs::path& original) {
    std::string audio="other";
    if(qmc::virtualmap::readMarker(map/"song.egg"))audio="marker";
    else if(slurp(map/"song.egg")==slurp(original/"song.egg"))audio="original";
    else if(qmc::isOpus(map/"song.egg")&&qmc::inspect(map/"song.egg",true).samples>0)audio="opus";
    int leftovers=0;
    for(const auto& entry:qmc::fs::directory_iterator(map))
        if(entry.path().filename().string().find(".qmc-tmp")!=std::string::npos)++leftovers;
    const auto beatmap=qmc::codec::readMapFile(map/"Expert.dat");
    const auto wanted=slurp(original/"Expert.dat");
    const auto cover=slurp(map/"cover.png");
    return {{"hash_ok",qmc::mapHash(map)==qmc::mapHash(original)},
            {"data_ok",std::string(beatmap.begin(),beatmap.end())==wanted},
            {"compressed",qmc::codec::isCompressedFile(map/"Expert.dat")},{"audio",audio},
            {"cover",cover==slurp(original/"cover.png")?"original":cover.size()==7?"jpg":"other"},{"leftovers",leftovers}};
}
// --convert-streaming|--convert-local|--restore root --server original [--kill-at n --signal path]
int virtualOperation(const std::string& mode,const qmc::fs::path& root,int argc,char** argv) {
    qmc::fs::path original,signal;int killAt=0;
    for(int i=3;i+1<argc;i+=2) {
        const std::string option=argv[i];
        if(option=="--server")original=argv[i+1];
        else if(option=="--signal")signal=argv[i+1];
        else if(option=="--kill-at")killAt=std::stoi(argv[i+1]);
    }
    if(killAt)qmc::test::setCrashCheckpoint([killAt,signal,seen=0](std::string_view phase)mutable {
        if(!phase.starts_with("map_")||++seen!=killAt)return;
        {std::ofstream out(signal,std::ios::binary);out<<phase;}
        for(;;)std::this_thread::sleep_for(std::chrono::milliseconds(100));
    });
    std::atomic_bool cancel{false};const auto server=serve(original);
    qmc::virtualmap::Conversion conversion;
    conversion.mode=mode=="--convert-local"?qmc::virtualmap::Mode::local:qmc::virtualmap::Mode::streaming;
    conversion.cover=[](std::span<const std::uint8_t>){return std::vector<std::uint8_t>{0xff,0xd8,0xff,0xe0,1,2,3};};
    const auto report=mode=="--restore"?qmc::restoreLibraries({root},{},server,cancel)
                                       :qmc::virtualmap::convert({root},conversion,server,cancel);
    std::cout<<report.dump()<<'\n';
    return report.at("errors")==0?0:1;
}
}
int main(int argc,char** argv) {
    try {
        qmc::configureBackgroundThread();
        check(argc>=3,"Usage: crash-worker --fixture map | --verify audio | --run map [--codec opus|vorbis] [--phase name --signal path]");
        const std::string mode=argv[1];const qmc::fs::path path=argv[2];
        if(mode=="--fixture") {fixture(path);return 0;}
        if(mode=="--map-fixture") {mapFixture(path);return 0;}
        if(mode=="--state") {check(argc>3,"Usage: --state map original");std::cout<<state(path,argv[3]).dump()<<'\n';return 0;}
        if(mode=="--convert-streaming"||mode=="--convert-local"||mode=="--restore")return virtualOperation(mode,path,argc,argv);
        if(mode=="--verify") {
            const auto info=qmc::inspect(path,true);
            std::cout<<nlohmann::json{{"codec",info.codec},{"target",info.previousTarget},{"samples",info.samples},{"rate",info.sampleRate},{"channels",info.channels}}.dump()<<'\n';return 0;
        }
        check(mode=="--run","Unknown crash worker mode");
        qmc::Options options;options.apply=true;std::string phase;qmc::fs::path signal;
        for(int i=3;i<argc;++i) {
            const std::string option=argv[i];check(i+1<argc,"Missing crash worker option value");
            if(option=="--codec")options.codec=argv[++i];
            else if(option=="--phase")phase=argv[++i];
            else if(option=="--signal")signal=argv[++i];
            else throw std::runtime_error("Unknown crash worker option");
        }
        if(!phase.empty()) {
            check(!signal.empty(),"Crash phase requires signal path");
            qmc::test::setCrashCheckpoint([phase,signal](std::string_view reached) {
                if(reached!=phase)return;
                {std::ofstream out(signal,std::ios::binary);out<<reached;out.close();check(bool(out),"Cannot write crash phase signal");}
                qmc::storage::syncFile(signal);
                // The parent kills this process externally. No destructors,
                // cancellation handlers or orderly exit can clean the journal.
                for(;;)std::this_thread::sleep_for(std::chrono::milliseconds(100));
            });
        }
        std::atomic_bool cancel{false};const auto report=qmc::run(path,options,cancel);
        std::cout<<report.dump()<<'\n';
        for(const auto& row:report.at("files"))if(row.at("status")=="error")return 1;
        return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 2;}
}
