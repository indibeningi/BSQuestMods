#include "opus_stream.hpp"
#include "compressor.hpp"
#include <opusfile.h>
#include <algorithm>
#include <climits>
#include <cstdio>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace qmc {
namespace {
std::atomic_uint pinnedSources{0};
std::atomic<PcmStreamPool*> existingPool{nullptr};
struct PinnedOpusFile {
    std::unique_ptr<FILE,decltype(&std::fclose)> file{nullptr,std::fclose};
    explicit PinnedOpusFile(const fs::path& path) {
#ifdef _WIN32
        const auto handle=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                      nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(handle!=INVALID_HANDLE_VALUE) {
            const auto fd=_open_osfhandle(reinterpret_cast<intptr_t>(handle),_O_RDONLY|_O_BINARY);
            if(fd<0)CloseHandle(handle);
            else {auto* opened=_fdopen(fd,"rb");if(opened)file.reset(opened);else _close(fd);}
        }
#else
        file.reset(std::fopen(path.c_str(),"rb"));
#endif
        if(!file)throw std::runtime_error("Cannot pin streaming Opus source");
        ++pinnedSources;
    }
    ~PinnedOpusFile(){file.reset();--pinnedSources;}
    static int read(void* value,unsigned char* data,int bytes) {
        auto* file=static_cast<FILE*>(value);
        const auto n=std::fread(data,1,static_cast<std::size_t>(bytes),file);
        return n?static_cast<int>(n):(std::ferror(file)?-1:0);
    }
    static int seek(void* value,opus_int64 offset,int whence) {
#ifdef _WIN32
        return _fseeki64(static_cast<FILE*>(value),offset,whence);
#else
        return fseeko(static_cast<FILE*>(value),offset,whence);
#endif
    }
    static opus_int64 tell(void* value) {
#ifdef _WIN32
        return _ftelli64(static_cast<FILE*>(value));
#else
        return ftello(static_cast<FILE*>(value));
#endif
    }
};
class OpusStreamDecoder final : public StreamDecoder {
    std::shared_ptr<PinnedOpusFile> source;
    std::unique_ptr<OggOpusFile,decltype(&op_free)> file{nullptr,op_free};
    StreamInfo format;
public:
    explicit OpusStreamDecoder(std::shared_ptr<PinnedOpusFile> pinned):source(std::move(pinned)) {
        static const OpusFileCallbacks callbacks{PinnedOpusFile::read,PinnedOpusFile::seek,PinnedOpusFile::tell,nullptr};
        std::clearerr(source->file.get());
        if(PinnedOpusFile::seek(source->file.get(),0,SEEK_SET)!=0)throw std::runtime_error("Cannot rewind streaming Opus source");
        int error{};file.reset(op_open_callbacks(source->file.get(),&callbacks,nullptr,0,&error));
        if(!file)throw std::runtime_error("Cannot open streaming Opus audio");
        const auto channels=op_channel_count(file.get(),-1);
        const auto frames=op_pcm_total(file.get(),-1);
        if(op_link_count(file.get())!=1 || channels<1 || channels>2 || frames<=0 || frames>INT_MAX || !op_seekable(file.get()))
            throw std::runtime_error("Unsupported streaming Opus geometry");
        format={std::uint32_t(frames),unsigned(channels)};
    }
    StreamInfo info() const override {return format;}
    void seek(std::uint32_t frame) override {
        if(op_pcm_seek(file.get(),frame)!=0)throw std::runtime_error("Opus stream seek failed");
    }
    std::size_t read(std::span<float> output) override {
        const auto n=op_read_float(file.get(),output.data(),static_cast<int>(output.size()),nullptr);
        if(n<0)throw std::runtime_error("Corrupt streaming Opus audio");
        return static_cast<std::size_t>(n);
    }
};
PcmStreamPool& pool() {
    // The process owns the pool; no static destructor runs after Unity/IL2CPP
    // unload. Tests use an ordinary PcmStreamPool with deterministic teardown.
    static auto* instance=[] {auto* value=new PcmStreamPool();existingPool.store(value);return value;}();return *instance;
}
}
std::shared_ptr<PcmStream> openPooledStream(StreamInfo info,PcmStream::Factory factory,StreamOptions options,
                                            const std::function<bool()>& cancelled) {
    if(cancelled&&cancelled())throw std::runtime_error("Audio load cancelled");
    auto stream=std::make_shared<PcmStream>(info,std::move(factory),options);
    pool().add(stream);
    const auto goal=std::min<std::uint64_t>(info.frames,std::uint64_t(options.blocks)*options.blockFrames);
    // Native decode continues independently of Unity focus/pause. Cancellation
    // remains observable while waiting; completed clips never depend on a task
    // whose producer is cancelled by later preview selection.
    while(stream->bufferedFrames()<goal) {
        stream->requestAudio();
        if(cancelled&&cancelled()) {stream->retire();throw std::runtime_error("Audio load cancelled");}
        if(stream->failed())throw std::runtime_error(stream->error());
        if(stream->stopped())throw std::runtime_error("Audio stream stopped before loading");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if(cancelled&&cancelled()) {stream->retire();throw std::runtime_error("Audio load cancelled");}
    stream->finishPriming();
    return stream;
}
std::shared_ptr<PcmStream> openOpusStream(const fs::path& path,StreamOptions options,const std::function<bool()>& cancelled) {
    if(cancelled&&cancelled())throw std::runtime_error("Opus load cancelled");
    // Metadata and later decoding use this exact descriptor. Atomic replacement
    // by compression/restoration cannot redirect a cached clip to new content.
    auto source=std::make_shared<PinnedOpusFile>(path);
    StreamInfo info;
    {OpusStreamDecoder probe(source);info=probe.info();}
    return openPooledStream(info,[source]{return std::make_unique<OpusStreamDecoder>(source);},options,cancelled);
}
std::size_t opusStreamResidentBytes() noexcept {auto* value=existingPool.load();return value?value->residentBytes():0;}
unsigned opusStreamResidentCount() noexcept {auto* value=existingPool.load();return value?value->residentStreams():0;}
unsigned opusStreamPinnedSources() noexcept {return pinnedSources.load();}
std::uint64_t opusStreamFailures() noexcept {return pcmStreamFailures();}
void cancelOpusStreams(){if(auto* value=existingPool.load())value->retireAll();}
}
