#include "pcm_stream.hpp"
#include <algorithm>
#include <array>
#include <climits>
#include <cstring>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace qmc {
namespace {
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<unsigned>::is_always_lock_free);
std::atomic_uint64_t selectionSequence{1};
std::atomic_uint64_t failures{0};
constexpr std::uint64_t stateMask = 3, ready = 1, reading = 2, writing = 3;
std::uint64_t tag(std::uint32_t epoch, std::uint32_t block, std::uint64_t state) {
    return (std::uint64_t(epoch) << 32) | (std::uint64_t(block) << 2) | state;
}
}
std::uint64_t pcmStreamFailures() noexcept {return failures.load();}
struct PcmStream::Impl {
    struct Slot { std::atomic_uint64_t control{0}; std::uint32_t frames{}; };
    struct Buffer {
        std::unique_ptr<Slot[]> slots;
        std::unique_ptr<float[]> samples;
        Buffer(unsigned blocks, std::size_t samplesPerBlock)
            : slots(std::make_unique<Slot[]>(blocks)), samples(std::make_unique<float[]>(blocks*samplesPerBlock)) {}
    };
    StreamInfo info;
    StreamOptions options;
    Factory factory;
    std::unique_ptr<StreamDecoder> decoder;
    std::unique_ptr<Buffer> buffer;
    // gate: 0 idle, 1 callback owns buffer pointer, 2 worker replaces pointer.
    // Concurrent callbacks fail once and emit silence instead of spinning.
    std::atomic_uint gate{0};
    std::atomic_uint64_t cursor{std::uint64_t(1)<<32};
    std::atomic_uint32_t seekSequence{1};
    std::atomic_uint64_t activity{1}, selection{selectionSequence.fetch_add(1)};
    std::atomic_uint64_t underruns{0};
    std::atomic_size_t bytes{0};
    // Epoch + absolute end frame. A late service publication cannot make a
    // newer seek appear primed, and reads reduce availability immediately.
    std::atomic_uint64_t buffered{0};
    std::atomic_bool stop{false}, failure{false}, closed{false}, prime{true};
    // Written once before failure's release-store; error() acquire-loads it.
    // Recording an allocation failure cannot allocate/throw inside service().
    std::array<char,256> message{};
    std::uint64_t observedActivity{};
    Clock::time_point last{};
    std::uint32_t decoderFrame{};
    bool decoderPositionKnown = false;
    Impl(StreamInfo value, Factory make, StreamOptions config) : info(value), options(config), factory(std::move(make)) {
        if (!info.frames || info.frames>INT_MAX || info.channels<1 || info.channels>2 ||
            !options.blockFrames || options.blockFrames>65536 || options.blocks<2 || options.blocks>64 || !factory)
            throw std::invalid_argument("Invalid bounded PCM stream geometry");
    }
    std::size_t samplesPerBlock() const noexcept { return std::size_t(options.blockFrames)*info.channels; }
    std::size_t capacityBytes() const noexcept { return samplesPerBlock()*options.blocks*sizeof(float); }
    bool discard() noexcept {
        unsigned expected=0;
        if (!gate.compare_exchange_strong(expected,2,std::memory_order_acquire)) return false;
        buffer.reset(); decoder.reset(); decoderPositionKnown=false;
        bytes.store(0,std::memory_order_release); buffered.store(0,std::memory_order_release);
        gate.store(0,std::memory_order_release);
        if (stop.load() || failure.load()) {
            factory={}; // Release the pinned source off the audio thread too.
            closed.store(true,std::memory_order_release);
        }
        return true;
    }
};
PcmStream::PcmStream(StreamInfo info, Factory factory, StreamOptions options)
    : impl(std::make_unique<Impl>(info,std::move(factory),options)) {}
PcmStream::~PcmStream() = default;
StreamInfo PcmStream::info() const noexcept {return impl->info;}
std::size_t PcmStream::residentBytes() const noexcept {return impl->bytes.load(std::memory_order_acquire);}
std::uint64_t PcmStream::underrunFrames() const noexcept {return impl->underruns.load();}
std::uint32_t PcmStream::bufferedFrames() const noexcept {
    const auto end=impl->buffered.load(std::memory_order_acquire),at=impl->cursor.load();
    if((end>>32)!=(at>>32)||std::uint32_t(end)<=std::uint32_t(at))return 0;
    return std::uint32_t(end)-std::uint32_t(at);
}
bool PcmStream::failed() const noexcept {return impl->failure.load(std::memory_order_acquire);}
std::string PcmStream::error() const {return failed()?std::string(impl->message.data()):std::string();}
bool PcmStream::retire() noexcept {impl->stop.store(true);return impl->closed.load(std::memory_order_acquire);}
bool PcmStream::stopped() const noexcept {return impl->stop.load()||impl->failure.load();}
unsigned PcmStream::priority() const noexcept {return impl->options.priority;}
std::uint64_t PcmStream::selectionOrder() const noexcept {return impl->selection.load();}
bool PcmStream::wantsAudio() const noexcept {return !stopped()&&std::uint32_t(impl->cursor.load())<impl->info.frames;}
void PcmStream::observe(Clock::time_point now) noexcept {
    const auto current=impl->activity.load();
    if (current!=impl->observedActivity) {impl->observedActivity=current;impl->last=now;}
}
PcmStream::Clock::time_point PcmStream::lastActivity() const noexcept {return impl->last;}
bool PcmStream::suspend() noexcept {return impl->discard();}
void PcmStream::requestAudio() noexcept {impl->activity.fetch_add(1);}
void PcmStream::finishPriming() noexcept {impl->prime.store(false);}
bool PcmStream::priming() const noexcept {return impl->prime.load();}
void PcmStream::seek(std::int64_t frame) noexcept {
    auto& s=*impl;
    if (s.stop.load()||s.failure.load()) return;
    const auto position=std::uint32_t(std::clamp<std::int64_t>(frame,0,s.info.frames));
    const auto epoch=s.seekSequence.fetch_add(1)+1;
    // exchange is the seek's linearization point. Concurrent seeks have unique
    // epochs; their order is defined by this exchange, not by epoch magnitude.
    s.cursor.exchange((std::uint64_t(epoch)<<32)|position);
    s.buffered.store(0);
    s.selection.store(selectionSequence.fetch_add(1));
    s.activity.fetch_add(1);
}
void PcmStream::read(std::span<float> output) noexcept {
    auto& s=*impl;
    std::fill(output.begin(),output.end(),0.f);
    if (s.stop.load()||s.failure.load()) return;
    auto position=s.cursor.load();
    const auto start=std::uint32_t(position);
    const auto count=std::min<std::size_t>(output.size()/s.info.channels,s.info.frames-start);
    std::size_t copied=0;
    unsigned expected=0;
    if (s.gate.compare_exchange_strong(expected,1,std::memory_order_acquire)) {
        if (s.buffer && !s.stop.load()) {
            std::size_t done=0;
            while (done<count) {
                const auto frame=std::uint32_t(start+done), index=frame/s.options.blockFrames;
                const auto offset=frame%s.options.blockFrames;
                const auto step=std::min<std::size_t>(count-done,s.options.blockFrames-offset);
                for (unsigned i=0;i<s.options.blocks;++i) {
                    auto& slot=s.buffer->slots[i];auto value=slot.control.load(std::memory_order_acquire);
                    // Immutable file blocks are keyed by absolute frame index.
                    // A new seek epoch can reuse already decoded matching data.
                    if ((value&stateMask)!=ready || (std::uint32_t(value)>>2)!=index) continue;
                    const auto wanted=value;
                    if (!slot.control.compare_exchange_strong(value,wanted+1,std::memory_order_acquire)) continue;
                    const auto available=slot.frames>offset?std::min<std::size_t>(step,slot.frames-offset):0;
                    std::copy_n(s.buffer->samples.get()+i*s.samplesPerBlock()+std::size_t(offset)*s.info.channels,
                                available*s.info.channels,output.data()+done*s.info.channels);
                    copied+=available;
                    slot.control.store(wanted,std::memory_order_release);
                    break;
                }
                done+=step;
            }
        }
        s.gate.store(0,std::memory_order_release);
    }
    // Silence consumed by Unity advances the timeline, so late decode never
    // plays an old block late. A concurrent seek must win over this advance.
    const auto next=(position&0xffffffff00000000ULL)|(start+count);
    if (!s.cursor.compare_exchange_strong(position,next) || s.stop.load()) {
        std::fill(output.begin(),output.end(),0.f);
    } else if (count>copied) s.underruns.fetch_add(count-copied);
    s.activity.fetch_add(1);
}
void PcmStream::service(unsigned maximumBlocks) noexcept {
    auto& s=*impl;
    if (stopped()) {s.discard();return;}
    if (!wantsAudio()) {s.buffered.store(0);return;}
    try {
        if (!s.buffer) {
            unsigned expected=0;
            if (!s.gate.compare_exchange_strong(expected,2,std::memory_order_acquire)) return;
            struct Unlock {std::atomic_uint& gate;~Unlock(){gate.store(0,std::memory_order_release);}} unlock{s.gate};
            auto decoder=s.factory();
            if (!decoder || decoder->info().frames!=s.info.frames || decoder->info().channels!=s.info.channels)
                throw std::runtime_error("Streaming audio geometry changed");
            auto buffer=std::make_unique<Impl::Buffer>(s.options.blocks,s.samplesPerBlock());
            s.decoder=std::move(decoder);s.buffer=std::move(buffer);s.decoderPositionKnown=false;
            s.bytes.store(s.capacityBytes(),std::memory_order_release);
        }
        const auto position=s.cursor.load();
        const auto frame=std::uint32_t(position), epoch=std::uint32_t(position>>32);
        const auto first=frame/s.options.blockFrames;
        unsigned filled=0;
        for (unsigned ahead=0;ahead<s.options.blocks && filled<maximumBlocks;++ahead) {
            const auto index=first+ahead;
            const auto begin=std::uint64_t(index)*s.options.blockFrames;
            if (begin>=s.info.frames || stopped() || std::uint32_t(s.cursor.load()>>32)!=epoch) break;
            const auto wanted=tag(epoch,index,ready);
            bool exists=false;
            for (unsigned i=0;i<s.options.blocks;++i) {
                const auto value=s.buffer->slots[i].control.load(std::memory_order_acquire);
                if ((std::uint32_t(value)>>2)==index && ((value&stateMask)==ready||(value&stateMask)==reading)) {exists=true;break;}
            }
            if (exists) continue;
            for (unsigned i=0;i<s.options.blocks;++i) {
                auto& slot=s.buffer->slots[i];auto old=slot.control.load(std::memory_order_acquire);
                const auto state=old&stateMask;
                const auto oldIndex=std::uint32_t(old)>>2;
                if (state==reading || state==writing) continue;
                if (state==ready && oldIndex>=first && oldIndex<first+s.options.blocks) continue;
                if (!slot.control.compare_exchange_strong(old,tag(epoch,index,writing),std::memory_order_acquire)) continue;
                try {
                    if (!s.decoderPositionKnown || s.decoderFrame!=begin) {
                        s.decoder->seek(std::uint32_t(begin));s.decoderFrame=std::uint32_t(begin);s.decoderPositionKnown=true;
                    }
                    const auto target=std::uint32_t(std::min<std::uint64_t>(s.options.blockFrames,s.info.frames-begin));
                    std::uint32_t total=0;
                    while (total<target && !stopped() && std::uint32_t(s.cursor.load()>>32)==epoch) {
                        auto output=std::span(s.buffer->samples.get()+i*s.samplesPerBlock()+std::size_t(total)*s.info.channels,
                                              std::size_t(target-total)*s.info.channels);
                        const auto n=s.decoder->read(output);
                        if (!n || n>target-total) throw std::runtime_error("Truncated or invalid streaming audio");
                        total+=std::uint32_t(n);s.decoderFrame+=std::uint32_t(n);
                    }
                    slot.frames=total;
                    slot.control.store(total==target && !stopped() && std::uint32_t(s.cursor.load()>>32)==epoch?wanted:0,
                                       std::memory_order_release);
                } catch (...) {slot.control.store(0,std::memory_order_release);throw;}
                ++filled;break;
            }
        }
        std::uint32_t contiguous=0;
        const auto current=s.cursor.load();
        if (std::uint32_t(current>>32)==epoch) {
            const auto at=std::uint32_t(current);
            for (unsigned ahead=0;ahead<s.options.blocks;++ahead) {
                const auto index=at/s.options.blockFrames+ahead;
                bool found=false;
                for (unsigned i=0;i<s.options.blocks;++i) {
                    auto value=s.buffer->slots[i].control.load(std::memory_order_acquire);
                    if ((std::uint32_t(value)>>2)==index && ((value&stateMask)==ready||(value&stateMask)==reading)) {found=true;break;}
                }
                if (!found) break;
                contiguous+=s.options.blockFrames-(ahead==0?at%s.options.blockFrames:0);
            }
            s.buffered.store((std::uint64_t(epoch)<<32)|(at+std::min(contiguous,s.info.frames-at)),std::memory_order_release);
        }
    } catch (...) {
        try {throw;} catch (const std::exception& e) {std::strncpy(s.message.data(),e.what(),s.message.size()-1);}
        catch (...) {std::strncpy(s.message.data(),"Unexpected streaming decoder failure",s.message.size()-1);}
        s.failure.store(true,std::memory_order_release);++failures;s.discard();
    }
}

struct PcmStreamPool::Impl {
    struct Candidate {
        std::shared_ptr<PcmStream> stream;
        bool priming;
        unsigned priority;
        std::uint64_t selection;
    };
    unsigned limit;
    std::chrono::milliseconds idle;
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::weak_ptr<PcmStream>> streams;
    std::atomic_bool stop{false};
    std::atomic_size_t bytes{0};
    std::atomic_uint resident{0};
    std::thread worker;
    Impl(unsigned n,std::chrono::milliseconds timeout):limit(n),idle(timeout) {
        if (!n || timeout<=std::chrono::milliseconds::zero()) throw std::invalid_argument("Invalid PCM pool limits");
        worker=std::thread([this]{
            try {run();}
            catch (...) {
                // A worker bookkeeping allocation failure must not terminate
                // the process or leave a priming Task waiting forever.
                stop=true;
                std::lock_guard lock(mutex);
                for(auto& weak:streams)if(auto s=weak.lock()){s->retire();while(!s->suspend())std::this_thread::yield();}
                bytes=0;resident=0;
            }
        });
    }
    ~Impl(){stop=true;changed.notify_one();worker.join();}
    void run() {
        std::vector<std::shared_ptr<PcmStream>> active;
        std::vector<Candidate> wanted;
        std::unique_lock lock(mutex);
        while (!stop) {
            active.clear();wanted.clear();
            std::erase_if(streams,[&](auto& weak){if(auto s=weak.lock()){active.push_back(std::move(s));return false;}return true;});
            lock.unlock();
            const auto now=PcmStream::Clock::now();
            for (auto& s:active) {
                s->observe(now);
                if(s->wantsAudio()&&now-s->lastActivity()<=idle)wanted.push_back({s,s->priming(),s->priority(),s->selectionOrder()});
                else s->suspend();
            }
            // Dormant cached clips need only a linear demand scan. Sort the
            // eligible subset, not thousands of inactive cache entries.
            std::sort(wanted.begin(),wanted.end(),[](const auto& a,const auto& b){
                // Snapshot keys: concurrent seek must not change the comparator
                // midway through std::sort and violate strict weak ordering.
                if (a.priming!=b.priming) return a.priming;
                if (a.priority!=b.priority) return a.priority>b.priority;
                return a.selection>b.selection;
            });
            for(std::size_t i=limit;i<wanted.size();++i)wanted[i].stream->suspend();
            if(wanted.size()>limit)wanted.resize(limit);
            // A reader may prevent an eviction for one callback. Count actual
            // resident buffers before opening replacements, never overcommit.
            unsigned count=0;for(auto& s:active) if(s->residentBytes()) ++count;
            for(auto& selected:wanted) {
                auto& s=selected.stream;
                const bool wasResident=s->residentBytes()!=0;
                if (wasResident || count<limit) {
                    s->service(2);
                    if (!wasResident && s->residentBytes()) ++count;
                    if (wasResident && !s->residentBytes()) --count;
                }
            }
            std::size_t total=0;count=0;
            for(auto& s:active) {total+=s->residentBytes();if(s->residentBytes())++count;}
            bytes.store(total);resident.store(count);
            lock.lock();
            changed.wait_for(lock,std::chrono::milliseconds(3),[&]{return stop.load();});
        }
        for(auto& w:streams) if(auto s=w.lock()) {s->retire();while(!s->suspend()) std::this_thread::yield();}
        bytes=0;resident=0;
    }
};
PcmStreamPool::PcmStreamPool(unsigned limit,std::chrono::milliseconds idle):impl(std::make_unique<Impl>(limit,idle)){}
PcmStreamPool::~PcmStreamPool()=default;
void PcmStreamPool::add(const std::shared_ptr<PcmStream>& stream) {
    if(!stream)throw std::invalid_argument("Cannot register a null PCM stream");
    std::lock_guard lock(impl->mutex);
    if(impl->stop)throw std::runtime_error("PCM stream worker stopped");
    impl->streams.push_back(stream);impl->changed.notify_one();
}
void PcmStreamPool::retireAll() {
    std::lock_guard lock(impl->mutex);
    for(auto& weak:impl->streams)if(auto stream=weak.lock())stream->retire();
    impl->changed.notify_one();
}
std::size_t PcmStreamPool::residentBytes() const noexcept {return impl->bytes.load();}
unsigned PcmStreamPool::residentStreams() const noexcept {return impl->resident.load();}
}
