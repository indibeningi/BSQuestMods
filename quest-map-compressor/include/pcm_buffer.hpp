#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <vector>

namespace qmc {
// Immutable, fully decoded PCM for Unity's streaming callbacks. The audio
// thread only copies memory: no decoder, filesystem, allocation or blocking.
class PcmCursor {
    std::shared_ptr<const std::vector<float>> pcm;
    std::atomic_uint64_t cursor{0};
    static constexpr unsigned retiredBit=1u<<31;
    std::atomic_uint readers{0};
    unsigned channels;
    const std::size_t samples;
public:
    PcmCursor(std::shared_ptr<const std::vector<float>> value,unsigned count):pcm(std::move(value)),channels(count),samples(pcm?pcm->size():0) {
        if(!pcm||!channels||pcm->size()%channels||pcm->size()>UINT32_MAX)throw std::invalid_argument("Invalid PCM geometry");
    }
    void seek(std::int64_t frame) noexcept {
        const auto frames=samples/channels;
        const auto offset=std::min<std::uint64_t>(frame<0?0:frame,frames)*channels;
        auto previous=cursor.load();
        while(!cursor.compare_exchange_weak(previous,((previous>>32)+1)<<32|offset)){}

    }
    // Called on Unity only after native clip destruction. New callbacks become
    // silent immediately. A collector retries if an existing reader is still
    // using PCM; allocation/destruction never runs on the audio callback.
    bool retire() noexcept {
        if((readers.fetch_or(retiredBit)&~retiredBit)!=0)return false;
        pcm.reset();return true;
    }
    void read(std::span<float> output) noexcept {
        auto active=readers.load();
        do {
            if(active&retiredBit){std::fill(output.begin(),output.end(),0.f);return;}
        }while(!readers.compare_exchange_weak(active,active+1));
        struct Reading {std::atomic_uint& readers;~Reading(){--readers;}} reading{readers};
        auto position=cursor.load();const auto offset=std::uint32_t(position);
        const auto count=std::min(output.size(),samples-offset);
        if(count)std::copy_n(pcm->data()+offset,count,output.data());
        std::fill(output.begin()+count,output.end(),0.f);
        // A simultaneous seek wins over advancing this completed audio block.
        cursor.compare_exchange_strong(position,(position&0xffffffff00000000ULL)|(offset+count));
    }
};
class PcmReservation {
    static inline std::atomic_size_t used{0};
    std::atomic_size_t bytes{0};
public:
    static constexpr std::size_t limit=384ULL*1024*1024;
    explicit PcmReservation(std::size_t requested) {
        auto current=used.load();
        do {if(requested>limit||current>limit-requested)throw std::runtime_error("Opus playback memory budget exhausted; release previous audio first");}
        while(!used.compare_exchange_weak(current,current+requested));
        bytes=requested;
    }
    void release() noexcept {used.fetch_sub(bytes.exchange(0));}
    ~PcmReservation(){release();}
    static std::size_t allocated(){return used.load();}
};
}
