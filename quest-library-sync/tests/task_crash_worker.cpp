#include "task.hpp"
#include "storage.hpp"
#include <miniz.h>
#include <fstream>
#include <iostream>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <thread>
using namespace qls;
void makeMap(const fs::path& p,const char* revision){
    fs::create_directories(p);
    storage::writeJson(p/"Info.dat",{{"_songFilename","song.ogg"},{"_difficultyBeatmapSets",Json::array({{{"_difficultyBeatmaps",Json::array({{{"_beatmapFilename","Expert.dat"}}})}}})}});
    std::ofstream(p/"Expert.dat")<<revision;std::ofstream(p/"song.ogg")<<revision;
}
void archive(const fs::path& p,const fs::path& zip){
    mz_zip_archive z{};if(!mz_zip_writer_init_file(&z,zip.string().c_str(),0))throw std::runtime_error("zip init");
    for(const auto& file:fs::directory_iterator(p))if(!mz_zip_writer_add_file(&z,file.path().filename().string().c_str(),file.path().string().c_str(),nullptr,0,MZ_BEST_SPEED))throw std::runtime_error("zip file");
    if(!mz_zip_writer_finalize_archive(&z))throw std::runtime_error("zip finish");mz_zip_writer_end(&z);
}
// Twenty-four songs, eight of them newer revisions of installed ones. The test kills
// this process at any moment and starts it again until it finishes.
int library(const std::string& mode,const fs::path& base){
    Options o;o.state=base/"state";o.roots={base/"songs"};o.playlistRoots={base/"playlists"};o.reserveBytes=0;o.retireBytes=2000000;
    const fs::path list=base/"playlists/all.bplist",server=base/"server";
    if(mode=="library-create"){
        fs::create_directories(o.state);fs::create_directories(o.roots[0]);fs::create_directories(o.playlistRoots[0]);fs::create_directories(server);
        Json ids=Json::array(),details=Json::object(),songs=Json::array();
        const auto published=[](const std::string& hash,const char* state,const char* date){return Json{{"hash",hash},{"state",state},{"createdAt",date},{"downloadURL","https://cdn.beatsaver.com/"+hash+".zip"}};};
        for(int i=0;i<24;++i){
            const auto name="m"+std::to_string(i);makeMap(server/name,name.c_str());std::ofstream(server/name/"song.ogg",std::ios::binary)<<std::string(150000,static_cast<char>('a'+i));
            const auto hash=mapHash(server/name);archive(server/name,server/(hash+".zip"));ids.push_back(hash);songs.push_back({{"hash",hash}});
            auto versions=Json::array({published(hash,"Published","2026-01-01")});
            if(i<8){const auto old=o.roots[0]/("old"+std::to_string(i));makeMap(old,("old"+std::to_string(i)).c_str());const auto before=mapHash(old);
                versions.push_back(published(before,"Uploaded","2025-01-01"));details[before]={{"versions",versions}};}
            details[hash]={{"versions",versions}};
        }
        Json value{{"playlistTitle","new"},{"songs",songs},{"customData",{{"syncURL","https://example.com/list.bplist"}}}};
        storage::writeJson(base/"server.json",{{"ids",ids},{"details",details},{"list",value}});
        value["playlistTitle"]="old";value["songs"]=Json::array();storage::writeJson(list,value);return 0;
    }
    const auto known=Json::parse(readText(base/"server.json"));std::mutex mutex;
    Download network=[&](const std::string&url,Payload&out,uint64_t,std::atomic_bool&cancel){
        {std::lock_guard guard(mutex);std::ofstream(base/"network.log",std::ios::app)<<url<<'\n';}
        std::string data;
        if(url.ends_with(".zip"))data=readText(server/url.substr(url.size()-44));
        else if(url.ends_with(".bplist"))data=known["list"].dump();
        else{const auto names=url.substr(36);Json answer=Json::object();for(size_t i=0;i<names.size();i+=41)if(known["details"].contains(names.substr(i,40)))answer[names.substr(i,40)]=known["details"][names.substr(i,40)];
            data=(names.size()==40?answer.at(names):answer).dump();}
        std::this_thread::sleep_for(std::chrono::milliseconds(15));if(cancel)throw std::runtime_error("Cancelled");
        out.expect(data.size());out.write(data.data(),data.size());
    };
    // Nothing the player had, nor any finished install, may ever be missing.
    applyRetirements(o.state);
    if(mode=="library-poison"){
        // Every map installs well except one that closes the program.
        o.ahead=0;const auto bad=known["ids"][10].get<std::string>();
        o.boundary=[&base,bad](const auto& point){if(point!="staged")return;std::ifstream log(base/"network.log");std::string line,last;while(std::getline(log,line))if(line.ends_with(".zip"))last=line;
            if(last.find(bad)!=std::string::npos)std::_Exit(73);};
    }
    std::atomic_bool stop{false};if(!pendingTask(o))Task::create(o,"both");Task task(o);
    while(task.pending())task.pass(stop,network,[](auto){});
    // Three random kills at the same map count as crashes of that map. Everything else
    // is in place, and asking again by hand, as here, brings it.
    if(mode=="library"&&fs::exists(o.state/"crash-guard.json")){
        CrashGuard(o.state).forget();auto again=Task::create(o,"both");
        while(again->pending())again->pass(stop,network,[](auto){});
    }
    if(postponedItems(task.snapshot(),"restart")||postponedItems(task.snapshot(),"space"))return 9;
    applyRetirements(o.state);size_t songs=0;
    for(const auto& item:fs::directory_iterator(o.roots[0])){if(!completeMap(item.path()))return 4;if(item.path().filename()!="QLS-"+mapHash(item.path()))return 5;++songs;}
    if(songs!=(mode=="library-poison"?23u:24u))return 6;
    if(leftovers(o)||fs::exists(base/".quest-library-sync-songs")||Json::parse(readText(list)).at("songs").size()!=24)return 3;
    for(const auto& item:fs::directory_iterator(o.state))if(item.path().filename().string().starts_with(".qmc-write-"))return 7;
    return 0;
}
int main(int argc,char**argv){try{
    if(argc<3)return 2;std::string mode=argv[1];fs::path base=fs::absolute(argv[2]);
    if(mode.starts_with("library"))return library(mode,base);
    Options o;o.state=base/"state";o.roots={base/"songs"};o.playlistRoots={base/"playlists"};o.reserveBytes=0;
    if(mode=="crash"){
        if(argc!=4)return 2;
        fs::create_directories(o.state);fs::create_directories(o.playlistRoots[0]);
        makeMap(o.roots[0]/"old","old");makeMap(base/"server","new");archive(base/"server",base/"server.zip");
        const auto old=mapHash(o.roots[0]/"old"),updated=mapHash(base/"server");
        storage::writeJson(base/"ids.json",{{"old",old},{"new",updated}});
        storage::writeJson(o.playlistRoots[0]/"one.bplist",{{"playlistTitle","old"},{"songs",Json::array({{{"hash",old}}})},{"customData",{{"syncURL","https://example.com/list.bplist"}}}});
        std::string point=argv[3];o.boundary=[point](const auto& reached){if(point==reached)std::_Exit(73);};
        Task::create(o,"both");
    }
    auto ids=Json::parse(readText(base/"ids.json"));auto old=ids.at("old").get<std::string>(),updated=ids.at("new").get<std::string>();
    Download network=[&](const std::string&url,Payload&out,uint64_t,std::atomic_bool&){
        const auto send=[&](const std::string&data){out.expect(data.size());out.write(data.data(),data.size());};
        std::ofstream(base/"network.log",std::ios::app)<<url<<'\n';
        if(url.ends_with(".zip")){send(readText(base/"server.zip"));return;}
        if(url.ends_with(".bplist")){send(Json{{"playlistTitle","new"},{"songs",Json::array({{{"hash",updated}}})}}.dump());return;}
        auto version=[&](const std::string&hash,const std::string&date){return Json{{"hash",hash},{"state","Published"},{"createdAt",date},{"downloadURL","https://cdn.beatsaver.com/"+hash+".zip"}};};
        send(Json{{"versions",Json::array({version(old,"2025-01-01"),version(updated,"2026-01-01")})}}.dump());
    };
    Task task(o);std::atomic_bool stop{false};auto progress=[](auto){};
    if(mode=="check-cancel"){
        if(task.pending()||task.snapshot().at("status")!="cancelled"||!fs::exists(o.roots[0]/"old"))return 7;
        return 0;
    }
    if(mode=="crash"&&std::string(argv[3])=="task-cancelled")task.cancel();
    if(task.pending())task.pass(stop,network,progress);
    if(mode=="crash")return 8;
    if(task.pending()||task.snapshot().at("status")!="completed"||fs::exists(o.state/"active.json"))return 3;
    applyRetirements(o.state);
    if(fs::exists(o.roots[0]/"old")||mapHash(o.roots[0]/("QLS-"+updated))!=updated)return 4;
    if(Json::parse(readText(o.playlistRoots[0]/"one.bplist")).at("playlistTitle")!="new")return 5;
    if(leftovers(o)||fs::exists(base/".quest-library-sync-songs"))return 6;
    std::cout<<"Durable task resumed and completed\n";return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
