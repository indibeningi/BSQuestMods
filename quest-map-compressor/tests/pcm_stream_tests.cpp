#include "pcm_stream.hpp"
#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
thread_local bool audioCallback=false;
std::atomic_uint audioAllocations{0},audioDeallocations{0},audioDecoderCalls{0};
void* operator new(std::size_t n) {if(audioCallback)++audioAllocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void* operator new[](std::size_t n) {return ::operator new(n);}
void operator delete(void* p) noexcept {if(audioCallback&&p)++audioDeallocations;std::free(p);}
void operator delete[](void* p) noexcept {::operator delete(p);}
void operator delete(void* p,std::size_t) noexcept {::operator delete(p);}
void operator delete[](void* p,std::size_t) noexcept {::operator delete(p);}
void check(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
template<class F> void eventually(F f,const char* message) {
    const auto until=std::chrono::steady_clock::now()+3s;
    while(!f()) {if(std::chrono::steady_clock::now()>until)throw std::runtime_error(message);std::this_thread::sleep_for(1ms);}
}
struct Control {
    std::atomic_uint opens{0},closes{0},reads{0},seeks{0};
    std::atomic_bool block{false},inside{false},fail{false};
};
struct Decoder:qmc::StreamDecoder {
    qmc::StreamInfo format;std::shared_ptr<Control> control;std::uint32_t frame{};
    Decoder(qmc::StreamInfo info,std::shared_ptr<Control> c):format(info),control(std::move(c)){++control->opens;}
    ~Decoder(){if(audioCallback)++audioDecoderCalls;++control->closes;}
    qmc::StreamInfo info() const override {return format;}
    void seek(std::uint32_t f) override {if(audioCallback)++audioDecoderCalls;++control->seeks;frame=f;}
    std::size_t read(std::span<float> output) override {
        if(audioCallback)++audioDecoderCalls;
        ++control->reads;control->inside=true;
        while(control->block)std::this_thread::yield();
        if(control->fail)throw std::runtime_error("injected decoder failure");
        const auto n=std::min<std::size_t>({17,output.size()/format.channels,format.frames-frame});
        for(std::size_t i=0;i<n*format.channels;++i)output[i]=float(std::size_t(frame)*format.channels+i+1);
        frame+=std::uint32_t(n);return n;
    }
};
std::shared_ptr<qmc::PcmStream> make(const std::shared_ptr<Control>& c,qmc::StreamOptions options={64,4,0},std::uint32_t frames=10000,unsigned channels=2) {
    const qmc::StreamInfo info{frames,channels};
    return std::make_shared<qmc::PcmStream>(info,[c,info]{return std::make_unique<Decoder>(info,c);},options);
}
void read(qmc::PcmStream& s,std::span<float> out) {audioCallback=true;s.read(out);audioCallback=false;}
void seek(qmc::PcmStream& s,std::int64_t frame) {audioCallback=true;s.seek(frame);audioCallback=false;}
void expect(std::span<const float> out,std::size_t first) {
    for(std::size_t i=0;i<out.size();++i)check(out[i]==float(first+i+1),"PCM absolute position mismatch");
}
bool silent(std::span<const float> out) {return std::all_of(out.begin(),out.end(),[](float x){return x==0;});}
int main() {
    try {
        {
            auto c=std::make_shared<Control>();auto s=make(c);std::vector<float> out(96);
            s->service(4);check(s->bufferedFrames()==256,"Prime window incomplete");
            const auto reads=c->reads.load();seek(*s,0);read(*s,out);
            expect(out,0);check(c->reads==reads&&s->underrunFrames()==0,"Create seek(0) discarded primed PCM");
            read(*s,out);expect(out,96);
            seek(*s,5000);read(*s,out);check(silent(out),"Seek outside window used stale PCM");
            check(s->underrunFrames()==48,"Underrun was not counted in frames");
            s->service(4);read(*s,out);expect(out,5048*2);
            seek(*s,9990);s->service(4);read(*s,out);
            expect(std::span(out).first(20),9990*2);check(silent(std::span(out).subspan(20)),"EOF tail not silent");
            check(!s->retire(),"Retire freed allocations synchronously");s->service();check(s->retire()&&s->residentBytes()==0,"Retire cleanup incomplete");
            seek(*s,0);read(*s,out);check(silent(out),"Retired callback not silent");
        }
        {
            auto c=std::make_shared<Control>();auto s=make(c);std::vector<float> out(64);
            s->service(4);s->finishPriming();check(s->suspend(),"Idle suspension failed");
            check(c->opens==c->closes&&s->residentBytes()==0,"Idle decoder/PCM retained");
            seek(*s,700);read(*s,out);check(silent(out),"Cold stream emitted stale samples");
            s->service(4);read(*s,out);expect(out,732*2);
            check(c->opens==2,"Suspended stream did not reopen");
        }
        {
            auto c=std::make_shared<Control>();auto s=make(c);c->block=true;
            std::thread worker([&]{s->service(4);});eventually([&]{return c->inside.load();},"Worker did not enter decoder");
            std::vector<float> out(128);const auto before=std::chrono::steady_clock::now();
            seek(*s,600);read(*s,out);check(silent(out),"Blocked producer exposed data");
            check(std::chrono::steady_clock::now()-before<50ms,"Audio waited for producer");
            check(!s->retire(),"Busy decoder destroyed synchronously");read(*s,out);check(silent(out),"Retire with decode in flight unsafe");
            c->block=false;worker.join();s->service();check(s->retire()&&c->opens==c->closes,"Retire leaked decoder");
        }
        {
            auto c=std::make_shared<Control>();auto s=make(c);c->fail=true;s->service();
            check(s->failed()&&s->error()=="injected decoder failure"&&s->residentBytes()==0,"Decoder failure not contained");
            std::vector<float> out(128);read(*s,out);check(silent(out),"Failed stream not silent");
        }
        {
            auto c=std::make_shared<Control>();auto s=make(c);s->service(4);s->finishPriming();
            std::atomic_bool stop{false},invalid{false};
            std::atomic_uint audioReads{0},pumps{0};std::barrier start(4);
            std::thread producer([&]{start.arrive_and_wait();while(!stop){s->service(2);++pumps;}});
            std::thread seeker([&]{start.arrive_and_wait();while(!audioReads||!pumps)std::this_thread::yield();
                for(unsigned i=0;i<10000;++i){seek(*s,(i*137)%9800);if(i%64==0)std::this_thread::yield();}stop=true;});
            std::thread audio([&]{std::vector<float> out(256);start.arrive_and_wait();while(!stop){read(*s,out);++audioReads;
                for(std::size_t i=1;i<out.size();++i)if(out[i]!=0&&out[i-1]!=0&&out[i]!=out[i-1]+1)invalid=true;}});
            start.arrive_and_wait();
            seeker.join();audio.join();producer.join();
            check(!invalid&&audioReads>0&&pumps>0,"Concurrent seek/read/decode mixed block contents or did not overlap");
            s->retire();s->service();check(s->retire(),"Race test retirement incomplete");
        }
        {
            qmc::PcmStreamPool pool(8,40ms);std::vector<std::shared_ptr<qmc::PcmStream>> cached;
            for(unsigned i=0;i<32;++i) {
                auto s=make(std::make_shared<Control>(),{64,4,i<8?1u:0u});pool.add(s);
                eventually([&]{s->requestAudio();return s->bufferedFrames()==256;},"Cache pressure starved priming");
                s->finishPriming();cached.push_back(s);
                check(pool.residentStreams()<=8&&pool.residentBytes()<=8*256*2*sizeof(float),"Global PCM pool exceeded limit");
            }
            eventually([&]{return pool.residentBytes()==0;},"Cached clips retained PCM after inactivity");
            auto first=cached.front();seek(*first,4000);
            eventually([&]{return first->bufferedFrames()>=128;},"Evicted cached clip failed to reactivate");
            std::vector<float> out(128);read(*first,out);expect(out,4000*2);
            pool.retireAll();eventually([&]{return pool.residentBytes()==0;},"Pool retirement retained PCM");
        }
        {
            // Demand from eight high-priority cached clips must not leave a new
            // lower-priority preview's load Task permanently waiting to prime.
            qmc::PcmStreamPool pool(8,1s);std::vector<std::shared_ptr<qmc::PcmStream>> games;
            for(unsigned i=0;i<8;++i){auto s=make(std::make_shared<Control>(),{64,4,1});pool.add(s);
                eventually([&]{s->requestAudio();return s->bufferedFrames()==256;},"Gameplay prime failed");s->finishPriming();games.push_back(s);}
            std::atomic_bool done{false};std::thread consumers([&]{std::vector<float> out(32);while(!done){for(auto& s:games)read(*s,out);std::this_thread::sleep_for(1ms);}});
            auto preview=make(std::make_shared<Control>());const auto start=std::chrono::steady_clock::now();pool.add(preview);
            eventually([&]{preview->requestAudio();return preview->bufferedFrames()==256;},"High-priority cache blocked new preview prime");
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();
            preview->finishPriming();done=true;consumers.join();
            check(pool.residentStreams()<=8,"Temporary priming priority exceeded pool capacity");
            std::cout<<"pressure prime observed "<<elapsed<<" ms\n";
        }
        check(audioAllocations==0&&audioDeallocations==0&&audioDecoderCalls==0,"Audio callback allocated/freed/called decoder");
        std::cout<<"PASS bounded PCM: timeline/underrun/seek0/EOF/idle/reactivation/concurrent seek/retire/failure/cache pressure; audio allocations=0 frees=0 decoder calls=0\n";
    } catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
