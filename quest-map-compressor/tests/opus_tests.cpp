#include "compressor.hpp"
#include "pcm_buffer.hpp"
#include <vorbis/vorbisenc.h>
#include <opusfile.h>
#include <cmath>
#include <fstream>
#include <iostream>
#include <numbers>
#include <chrono>
#include <thread>

void check(bool v, const char* message) { if (!v) throw std::runtime_error(message); }
float signal(double t) { return t < .25 ? 0.f : static_cast<float>(.4 * std::sin(2 * std::numbers::pi * (300 * t + 250 * t * t))); }
void fixture(const qmc::fs::path& path, int rate, int channels, bool dense = false, int processedTarget = 0) {
    vorbis_info info; vorbis_info_init(&info);
    check(vorbis_encode_init_vbr(&info, channels, rate, .7f) == 0, "Vorbis fixture init");
    vorbis_comment comment; vorbis_comment_init(&comment);
    if (processedTarget) vorbis_comment_add_tag(&comment, "QMC_TARGET_KBPS", std::to_string(processedTarget).c_str());
    vorbis_dsp_state dsp; vorbis_analysis_init(&dsp, &info);
    vorbis_block block; vorbis_block_init(&dsp, &block);
    ogg_stream_state stream; ogg_stream_init(&stream, 12345);
    std::ofstream output(path, std::ios::binary);
    ogg_page page;
    auto write = [&] { output.write(reinterpret_cast<char*>(page.header), page.header_len); output.write(reinterpret_cast<char*>(page.body), page.body_len); };
    ogg_packet h1, h2, h3; vorbis_analysis_headerout(&dsp, &comment, &h1, &h2, &h3);
    for (auto* h : {&h1, &h2, &h3}) ogg_stream_packetin(&stream, h);
    while (ogg_stream_flush(&stream, &page)) write();
    std::uint32_t random = 123456789;
    const int length = rate * 2 + 17; // Non-frame-aligned duration exercises end trimming.
    for (int offset = 0; offset <= length;) {
        const int count = std::min(1024, length - offset);
        if (count) {
            auto** pcm = vorbis_analysis_buffer(&dsp, count);
            for (int c = 0; c < channels; ++c) for (int i = 0; i < count; ++i) {
                random = 1664525U * random + 1013904223U;
                pcm[c][i] = dense ? (float(random >> 8) / 16777216.f - .5f) * .8f
                                 : signal(double(offset + i) / rate) * (c ? .7f : 1.f);
            }
        }
        vorbis_analysis_wrote(&dsp, count);
        while (vorbis_analysis_blockout(&dsp, &block) == 1) {
            vorbis_analysis(&block, nullptr); vorbis_bitrate_addblock(&block);
            ogg_packet packet;
            while (vorbis_bitrate_flushpacket(&dsp, &packet)) {
                ogg_stream_packetin(&stream, &packet);
                while (ogg_stream_pageout(&stream, &page)) write();
            }
        }
        if (!count) break;
        offset += count;
    }
    while (ogg_stream_flush(&stream, &page)) write();
    ogg_stream_clear(&stream); vorbis_block_clear(&block); vorbis_dsp_clear(&dsp); vorbis_comment_clear(&comment); vorbis_info_clear(&info);
}
int main() {
    const auto folder = qmc::fs::temp_directory_path() / ("qmc-opus-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    qmc::fs::create_directory(folder);
    try {
        {
            qmc::PcmReservation entire(qmc::PcmReservation::limit);
            bool denied=false;try{qmc::PcmReservation extra(1);}catch(...){denied=true;}
            check(denied,"Global PCM budget allowed overcommit");
            entire.release();entire.release();check(qmc::PcmReservation::allocated()==0,"PCM budget double release");
        }
        {
            auto pcm=std::make_shared<const std::vector<float>>(100000,0.25f);
            std::weak_ptr<const std::vector<float>> weak=pcm;
            qmc::PcmCursor cursor(std::move(pcm),2);
            std::atomic_bool stop=false,started=false,invalid=false;
            std::thread audio([&]{
                std::vector<float> block(100000);
                while(!stop){cursor.seek(0);cursor.read(block);started=true;
                    if(!std::all_of(block.begin(),block.end(),[](float v){return v==0.f||v==0.25f;}))invalid=true;
                }
            });
            while(!started)std::this_thread::yield();
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(1);
            bool retired=false;
            while(!(retired=cursor.retire())&&std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
            stop=true;audio.join();
            check(retired&&weak.expired()&&!invalid,"Retiring a streaming clip did not safely release PCM");
            std::vector<float> silence(128,1.f);cursor.seek(0);cursor.read(silence);
            check(std::all_of(silence.begin(),silence.end(),[](float v){return v==0;}),"Retired audio callback accessed released PCM");
            check(cursor.retire(),"Repeated streaming retirement failed");
        }
        qmc::AudioInfo shortSong; shortSong.channels = 2; shortSong.sampleRate = 44100; shortSong.samples = 44100 * 60;
        check(qmc::opusPlaybackFits(shortSong), "Normal song rejected by playback cap");
        auto longSong = shortSong; longSong.samples = 44100LL * 3600;
        check(!qmc::opusPlaybackFits(longSong), "Long unplayable song would be converted");
        for (int rate : {44100, 48000}) for (int channels : {1, 2}) {
            const auto input = folder / "song.egg", output = folder / "result.egg";
            fixture(input, rate, channels);
            const auto source = qmc::inspect(input, true);
            std::atomic_bool cancel{false}; qmc::encodeOpus(input, output, 128, cancel);
            check(qmc::isOpus(output) && !qmc::isOpus(input), "Codec detection");
            const auto info = qmc::inspect(output, true);
            check(info.codec == "opus" && info.channels == channels && info.sampleRate == 48000 && info.previousTarget == 128, "Opus metadata");
            check(std::abs(info.samples - (source.samples * 48000 + rate / 2) / rate) <= 1, "Duration changed");
            const auto pcm = qmc::decodeOpus(output, 8 * 1024 * 1024);
            check(pcm.size() == static_cast<size_t>(info.samples) * channels, "PCM length");
            std::vector<float> chunks;
            qmc::decodeOpusChunks(output,8*1024*1024,[&](std::vector<float> block,std::size_t offset) {
                check(offset==chunks.size()&&block.size()<=65536*channels,"Invalid bounded PCM chunk");
                chunks.insert(chunks.end(),block.begin(),block.end());
            });
            check(chunks==pcm,"Chunked decoder changed audio samples");
            bool interrupted=false;unsigned delivered=0;
            try {qmc::decodeOpusChunks(output,8*1024*1024,[&](auto,std::size_t){++delivered;},[&]{return delivered>0;});}
            catch(...){interrupted=true;}
            check(interrupted&&delivered==1,"Chunk cancellation did not stop after first delivery");
            auto resident=std::make_shared<const std::vector<float>>(pcm);
            qmc::PcmCursor cursor(resident,channels);std::vector<float> readback(4096);
            cursor.seek(48000);cursor.read(readback);
            check(std::equal(readback.begin(),readback.end(),pcm.begin()+48000*channels),"Streaming PCM seek changed samples");
            cursor.seek(info.samples-1);cursor.read(readback);
            check(std::equal(readback.begin(),readback.begin()+channels,pcm.end()-channels),"Streaming PCM final frame mismatch");
            check(std::all_of(readback.begin()+channels,readback.end(),[](float value){return value==0;}),"Streaming PCM EOF must return silence");
            double best = -1; int bestLag = 999;
            for (int lag = -32; lag <= 32; ++lag) {
                double dot{}, a{}, b{};
                for (int i = 24000; i < 72000; ++i) {
                    const double x = signal(double(i + lag) / 48000), y = pcm[i * channels];
                    check(std::isfinite(y), "Non-finite PCM"); dot += x * y; a += x * x; b += y * y;
                }
                const double correlation = dot / std::sqrt(a * b);
                if (correlation > best) { best = correlation; bestLag = lag; }
            }
            check(best > .95 && std::abs(bestLag) <= 2, "Unexpected Opus timing shift");
            bool rejected = false;
            try { qmc::decodeOpus(output, 64); } catch (...) { rejected = true; }
            check(rejected, "PCM memory cap ignored");
            rejected = false;
            try { qmc::decodeOpus(output, 8 * 1024 * 1024, [] { return true; }); } catch (...) { rejected = true; }
            check(rejected, "Decode cancellation ignored");
            int error{}; auto* opus = op_open_file(output.string().c_str(), &error);
            check(opus && op_pcm_seek(opus, 48000) == 0, "Opus seek failed");
            float seek[4096]; const int count = op_read_float(opus, seek, 4096, nullptr);
            check(count > 0, "Opus seek read failed");
            double seekError{}, seekDot{}, seekA{}, seekB{};
            for (int i = 0; i < count * channels; ++i) {
                const double x = seek[i], y = pcm[48000 * channels + i];
                seekError = std::max(seekError, std::abs(x - y)); seekDot += x * y; seekA += x * x; seekB += y * y;
            }
            const double seekCorrelation = seekDot / std::sqrt(seekA * seekB);
            // Stateful Opus seeks use pre-roll and need not be bit-identical to
            // uninterrupted decoding. Verify the exact timeline and correlation.
            std::cout << "Seek: " << rate << "/" << channels << " count=" << count << " maxdiff=" << seekError << " correlation=" << seekCorrelation << " tell=" << op_pcm_tell(opus) << "\n";
            check(op_pcm_tell(opus) == 48000 + count && seekCorrelation > .99, "Seek timing mismatch");
            op_free(opus);
            std::cout << rate << " Hz / " << channels << " channels: duration, decode, seek, cancellation OK; lag " << bestLag << "\n";
        }
        {
            std::ofstream info(folder / "Info.dat");
            info << R"({"song":{"title":"Separate preview"},"audio":{"songFilename":"song.egg","previewFilename":"result.egg"}})";
        }
        const auto maps = qmc::discover(folder);
        check(maps.size() == 1 && maps.front().audio.size() == 2 && maps.front().songAudio == qmc::fs::canonical(folder / "song.egg"),
              "Preview audio incorrectly selected for song duration");
        const auto library = folder / "selection-source";
        qmc::fs::create_directory(library);
        qmc::fs::copy_file(folder / "song.egg", library / "song.egg");
        { std::ofstream info(library / "Info.dat"); info << R"({"_songName":"Safe test","_songFilename":"song.egg"})"; }
        auto bytes = [](const auto& path) { std::ifstream file(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(file), {}); };
        const auto originalAudio = bytes(library / "song.egg"), originalInfo = bytes(library / "Info.dat");
        std::atomic_bool cancelled{false};
        const auto sample = qmc::prepareOpusTest(library, folder / "sample-cache/sample.egg", 128, cancelled);
        check(sample.name == "Safe test" && qmc::isOpus(sample.output) && sample.opusInfo.sampleRate == 48000, "Safe test sample not prepared");
        check(bytes(library / "song.egg") == originalAudio && bytes(library / "Info.dat") == originalInfo, "Test modified original map");
        bool rejected = false;
        try { qmc::prepareOpusTest(library, library / "song.egg", 128, cancelled); } catch (...) { rejected = true; }
        check(rejected, "Test allowed overwriting original library");
        rejected = false;
        try { qmc::prepareOpusTest(library, folder / "sample-cache/sample.egg", 128, cancelled, [&](const auto&) { cancelled = true; }); } catch (...) { rejected = true; }
        check(rejected && !qmc::fs::exists(folder / "sample-cache/sample.egg.partial"), "Cancelled test left partial output");
        check(bytes(library / "song.egg") == originalAudio && bytes(library / "Info.dat") == originalInfo, "Cancelled test modified original");
        // Low-bitrate sources must stay untouched even when changing codecs.
        cancelled = false;
        qmc::Options options; options.apply = true;
        check(options.bitrateKbps == 128 && options.codec == "opus", "Library defaults are not Opus 128");
        const auto lowBitrate = qmc::run(library, options, cancelled);
        check(lowBitrate["saved_bytes"] == 0 && bytes(library / "song.egg") == originalAudio,
              "Low-bitrate Vorbis was enlarged or recompressed");
        // Library conversion reduces actual size and continues past a damaged map.
        const auto batch = folder / "batch";
        qmc::fs::create_directories(batch / "good"); qmc::fs::create_directories(batch / "broken");
        fixture(batch / "good/song.egg", 48000, 2, true);
        qmc::fs::copy_file(library / "Info.dat", batch / "good/Info.dat");
        { std::ofstream bad(batch / "broken/Info.dat"); bad << "{broken"; }
        cancelled = false;
        const auto beforeBytes = qmc::fs::file_size(batch / "good/song.egg");
        const auto result = qmc::run(batch, options, cancelled);
        check(qmc::isOpus(batch / "good/song.egg"), "Eligible high-bitrate Vorbis was not converted to Opus");
        check(qmc::fs::file_size(batch / "good/song.egg") <= beforeBytes * .95, "Compression failed actual 5% saving requirement");
        check(result["saved_bytes"].get<std::int64_t>() == static_cast<std::int64_t>(beforeBytes) - static_cast<std::int64_t>(qmc::fs::file_size(batch / "good/song.egg")), "Signed space accounting failed");
        bool sawError = false;
        for (const auto& row : result["files"]) if (row["status"] == "error" && row.value("phase", "") == "scan") sawError = true;
        check(sawError, "Damaged map was not reported");
        check(bytes(batch / "good/Info.dat") == originalInfo, "Batch conversion changed map JSON");
        const auto opusBefore = bytes(batch / "good/song.egg");
        const auto repeated = qmc::run(batch, options, cancelled);
        check(repeated["saved_bytes"] == 0 && bytes(batch / "good/song.egg") == opusBefore, "Repeated batch recompressed Opus");
        // A previous Vorbis conversion must never be recoded, even at lower target.
        fixture(batch / "good/song.egg", 48000, 2, true, 192);
        const auto processed = bytes(batch / "good/song.egg");
        options.bitrateKbps = 96;
        const auto marked = qmc::run(batch, options, cancelled);
        check(marked["saved_bytes"] == 0 && bytes(batch / "good/song.egg") == processed,
              "Marked Vorbis was recoded with another lossy generation");
        cancelled = true;
        rejected = false;
        try { qmc::inspect(batch / "good/song.egg", true, &cancelled); } catch (...) { rejected = true; }
        check(rejected, "Full-audio validation ignored cancellation");
        qmc::fs::remove_all(folder); return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; qmc::fs::remove_all(folder); return 1; }
}
