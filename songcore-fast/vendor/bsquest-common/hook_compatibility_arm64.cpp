#include "beatsaber-hook/shared/inline-hook/And64InlineHook.hpp"
#include <sys/mman.h>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
constexpr uint32_t nop=0xd503201f, ret=0xd65f03c0;
void check(bool condition,const char* message) {
    if(!condition){std::fprintf(stderr,"FAIL: %s\n",message);std::exit(1);}
}
uint64_t replacement(){return 123;}
void flush(void* p,size_t bytes){__builtin___clear_cache(static_cast<char*>(p),static_cast<char*>(p)+bytes);}
}
int main() {
    auto* memory=static_cast<uint32_t*>(mmap(nullptr,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
    check(memory!=MAP_FAILED,"executable test allocation");
    // Low pointer words deliberately resemble load instructions. They must
    // remain data, including when the source has the alignment NOP prefix.
    for(bool unaligned:{false,true}) for(uint64_t target:{0x7a9cb5f2f0ULL,0x7a9c000050ULL,0x7a58000050ULL}) {
        auto* entry=memory+(unaligned?1:0);
        auto* stub=entry+(unaligned?1:0);
        entry[0]=nop;stub[0]=0x58000051;stub[1]=0xd61f0220;
        std::memcpy(stub+2,&target,sizeof(target));flush(entry,20);
        void* original=nullptr;
        A64HookFunction(entry,reinterpret_cast<void*>(&replacement),&original);
        check(original!=nullptr,"chained trampoline");
        auto* code=static_cast<uint32_t*>(original);uint64_t copied=0;
        std::memcpy(&copied,code+2,sizeof(copied));
        check(code[0]==0x58000051 && code[1]==0xd61f0220 && copied==target,"embedded branch pointer preserved");
        check(reinterpret_cast<uint64_t(*)()>(entry)()==123,"replacement runs");
    }
    // A real backwards PC-relative literal: the upstream unsigned mask turns
    // its negative displacement into an address roughly 4 GiB too high.
    const uint64_t value=42;std::memcpy(memory,&value,sizeof(value));
    auto* entry=memory+16;
    entry[0]=0x58fffe00;entry[1]=ret;entry[2]=nop;entry[3]=nop;entry[4]=nop;
    flush(memory,128);
    check(reinterpret_cast<uint64_t(*)()>(entry)()==42,"original negative literal");
    void* original=nullptr;
    A64HookFunction(entry,reinterpret_cast<void*>(&replacement),&original);
    check(original && reinterpret_cast<uint64_t(*)()>(original)()==42,"negative literal trampoline");
    check(reinterpret_cast<uint64_t(*)()>(entry)()==123,"negative literal replacement");
    for(uint32_t instruction:{0x10fffe00u,0xf0ffffe0u}) { // ADR -64 / ADRP previous page
        const auto expected=reinterpret_cast<uint64_t>(memory)-(instruction==0xf0ffffe0u?4096:0);
        entry[0]=instruction;entry[1]=ret;entry[2]=nop;entry[3]=nop;entry[4]=nop;
        flush(entry,20);
        check(reinterpret_cast<uint64_t(*)()>(entry)()==expected,"original negative address");
        original=nullptr;
        A64HookFunction(entry,reinterpret_cast<void*>(&replacement),&original);
        check(original && reinterpret_cast<uint64_t(*)()>(original)()==expected,"negative address trampoline");
    }
    munmap(memory,4096);
    std::puts("PASS: six chained pointer patterns and executable negative LDR/ADR/ADRP relocations");
}
