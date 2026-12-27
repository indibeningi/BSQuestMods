#pragma once
#include <array>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <string>
#if defined(__ARM_FEATURE_SHA2) || defined(__ARM_FEATURE_CRYPTO)
#include <arm_neon.h>
#define QLS_SHA1_HARDWARE 1
#endif
namespace qls {
class Sha1 {
    std::array<std::uint32_t,5> state{0x67452301,0xefcdab89,0x98badcfe,0x10325476,0xc3d2e1f0};
    std::array<unsigned char,64> buffer{};
    std::uint64_t bytes = 0;
    std::size_t used = 0;
#ifdef QLS_SHA1_HARDWARE
    void compress(const unsigned char* data, std::size_t blocks) {
        uint32x4_t abcd = vld1q_u32(state.data());
        std::uint32_t e = state[4];
        const uint32x4_t k0 = vdupq_n_u32(0x5a827999), k1 = vdupq_n_u32(0x6ed9eba1),
                         k2 = vdupq_n_u32(0x8f1bbcdc), k3 = vdupq_n_u32(0xca62c1d6);
        for (; blocks; --blocks, data += 64) {
            const uint32x4_t abcd0 = abcd;
            const std::uint32_t e0 = e;
            uint32x4_t w[4];
            for (int i = 0; i < 4; ++i) w[i] = vreinterpretq_u32_u8(vrev32q_u8(vld1q_u8(data + 16 * i)));
            // Twenty groups of four rounds; the schedule rotates through w.
            for (int group = 0; group < 20; ++group) {
                auto& next = w[group % 4];
                if (group >= 4) next = vsha1su1q_u32(vsha1su0q_u32(next, w[(group + 1) % 4], w[(group + 2) % 4]), w[(group + 3) % 4]);
                const std::uint32_t rotated = vsha1h_u32(vgetq_lane_u32(abcd, 0));
                if (group < 5) abcd = vsha1cq_u32(abcd, e, vaddq_u32(next, k0));
                else if (group < 10) abcd = vsha1pq_u32(abcd, e, vaddq_u32(next, k1));
                else if (group < 15) abcd = vsha1mq_u32(abcd, e, vaddq_u32(next, k2));
                else abcd = vsha1pq_u32(abcd, e, vaddq_u32(next, k3));
                e = rotated;
            }
            abcd = vaddq_u32(abcd, abcd0);
            e += e0;
        }
        vst1q_u32(state.data(), abcd);
        state[4] = e;
    }
#else
    void compress(const unsigned char* data, std::size_t blocks) {
        for (; blocks; --blocks, data += 64) block(data);
    }
    void block(const unsigned char* data) {
        std::uint32_t w[80];
        for (int i=0;i<16;++i) w[i]=(std::uint32_t(data[i*4])<<24)|(std::uint32_t(data[i*4+1])<<16)|(std::uint32_t(data[i*4+2])<<8)|data[i*4+3];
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
#endif
public:
    void add(const void* data,std::size_t count) {
        auto* p=static_cast<const unsigned char*>(data);bytes+=count;
        if(used) {auto n=std::min(count,buffer.size()-used);std::copy_n(p,n,buffer.data()+used);p+=n;count-=n;used+=n;if(used<64)return;compress(buffer.data(),1);used=0;}
        // Whole blocks are compressed where they are, without copying.
        compress(p,count/64);p+=count-count%64;count%=64;
        std::copy_n(p,count,buffer.data());used=count;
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
}
