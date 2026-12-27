#include "opus_stream.hpp"
#include "compressor.hpp"
#include <opusenc.h>
#include <opusfile.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <thread>

using namespace std::chrono_literals;
void check(bool value,const char* message){if(!value)throw std::runtime_error(message);}
template<class F> void eventually(F f,const char* message) {
    const auto end=std::chrono::steady_clock::now()+5s;
    while(!f()){if(std::chrono::steady_clock::now()>end)throw std::runtime_error(message);std::this_thread::sleep_for(2ms);}
}
void fixture(const qmc::fs::path& path,unsigned channels,unsigned seconds,float frequency) {
    auto* comments=ope_comments_create();check(comments,"Opus comments allocation failed");
    int error{};auto* encoder=ope_encoder_create_file(path.string().c_str(),comments,48000,channels,0,&error);
    ope_comments_destroy(comments);check(encoder,"Opus fixture open failed");
    struct Close{OggOpusEnc* value;~Close(){ope_encoder_destroy(value);}} close{encoder};
    check(ope_encoder_ctl(encoder,OPUS_SET_COMPLEXITY(3))==0,"Opus fixture configuration failed");
    std::vector<float> samples(1024*channels);
    for(unsigned offset=0;offset<seconds*48000;offset+=1024) {
        const auto frames=std::min(1024u,seconds*48000-offset);
        for(unsigned i=0;i<frames;++i)for(unsigned c=0;c<channels;++c)
            samples[i*channels+c]=float(.3*std::sin(2*std::numbers::pi*(offset+i)*frequency/48000))*(c?.7f:1.f);
        check(ope_encoder_write_float(encoder,samples.data(),frames)==0,"Opus fixture write failed");
    }
    check(ope_encoder_drain(encoder)==0,"Opus fixture drain failed");
}
void compare(std::span<const float> actual,std::span<const float> expected) {
    check(actual.size()==expected.size(),"PCM comparison size mismatch");
    double error=0,energy=0;
    for(std::size_t i=0;i<actual.size();++i){error+=std::pow(actual[i]-expected[i],2);energy+=actual[i]*actual[i];}
    check(std::sqrt(energy/actual.size())>.05,"Stream unexpectedly silent");
    if(std::sqrt(error/actual.size())>=.002) {
        std::cerr<<"comparison RMS error="<<std::sqrt(error/actual.size())<<" actual="<<actual[0]<<","<<actual[1]<<" reference="<<expected[0]<<","<<expected[1]<<'\n';
        throw std::runtime_error("Stream seek/source samples differ from reference decoder");
    }
}
std::vector<float> referenceSeek(const qmc::fs::path& path,unsigned blockStart,unsigned frames,unsigned channels) {
    int error{};std::unique_ptr<OggOpusFile,decltype(&op_free)> decoder(op_open_file(path.string().c_str(),&error),op_free);
    check(bool(decoder)&&op_pcm_seek(decoder.get(),blockStart)==0,"Reference seek failed");
    std::vector<float> result(frames*channels);std::size_t written=0;
    while(written<result.size()) {
        const auto n=op_read_float(decoder.get(),result.data()+written,int(result.size()-written),nullptr);
        check(n>0,"Reference seek decode failed");written+=std::size_t(n)*channels;
    }
    return result;
}
int main() {
    const auto folder=qmc::fs::temp_directory_path()/std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    qmc::fs::create_directory(folder);
    try {
        const auto path=folder/"song.egg",replacement=folder/"replacement.egg",old=folder/"old.egg";
        fixture(path,2,6,431);fixture(replacement,1,3,997);
        const auto a=qmc::decodeOpus(path,8*1024*1024),b=qmc::decodeOpus(replacement,8*1024*1024);
        // Opus random access uses a finite decoder preroll and need not be
        // bit-identical to decoding from frame zero. Use a separate libopusfile
        // decoder's sample-accurate seek as the oracle for the reopened stream.
        const auto seekReference=referenceSeek(path,118784,1216+1024,2);
        auto stream=qmc::openOpusStream(path,{4096,8,0});
        check(stream->info().channels==2&&stream->info().frames==288000,"Initial stream geometry mismatch");
        std::vector<float> output(2048);stream->seek(0);stream->read(output);compare(output,std::span(a).first(output.size()));
        eventually([&]{return stream->residentBytes()==0;},"Idle real Opus stream retained PCM");
        check(qmc::opusStreamPinnedSources()==1,"Idle source descriptor was not retained");
        qmc::fs::rename(path,old);qmc::fs::rename(replacement,path);qmc::fs::remove(old);
        stream->seek(120000);
        const auto start=std::chrono::steady_clock::now();
        eventually([&]{stream->requestAudio();return stream->bufferedFrames()>=1024;},"Pinned stream did not reopen after file replacement");
        const auto refill=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();
        stream->read(output);compare(output,std::span(seekReference).subspan(1216*2,output.size()));
        auto fresh=qmc::openOpusStream(path,{4096,8,0});
        check(fresh->info().channels==1&&fresh->info().frames==144000,"New clip failed to load replacement file");
        fresh->read(output);compare(output,std::span(b).first(output.size()));
        stream->retire();fresh->retire();
        eventually([&]{return stream->retire()&&fresh->retire()&&qmc::opusStreamPinnedSources()==0;},"Retired wrappers retained pinned descriptors");
        std::fill(output.begin(),output.end(),1.f);stream->seek(0);stream->read(output);
        check(std::all_of(output.begin(),output.end(),[](float v){return v==0;}),"Retired real Opus callback not silent");
        unsigned calls=0;bool cancelled=false;
        try{qmc::openOpusStream(path,{},[&]{return ++calls>1;});}catch(const std::runtime_error&){cancelled=true;}
        check(cancelled,"Priming cancellation ignored");
        eventually([&]{return qmc::opusStreamPinnedSources()==0;},"Cancelled prime leaked source");
        check(qmc::opusStreamResidentBytes()<=8*12*8192*2*sizeof(float),"Real Opus pool exceeded default PCM cap");
        qmc::fs::remove_all(folder);
        std::cout<<"PASS Opus streaming: prime, seek0, idle, exact pinned source across replacement, new source, cancellation, retirement closes retained descriptors; seek refill observed "<<refill<<" ms\n";
    }catch(const std::exception& e){qmc::cancelOpusStreams();std::cerr<<e.what()<<'\n';return 1;}
}
