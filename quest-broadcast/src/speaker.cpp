#include "speaker.hpp"
#include "java_net.hpp"
#include "log.hpp"
#include "worker.hpp"
#include <aaudio/AAudio.h>
#include <atomic>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaDataSource.h>
#include <media/NdkMediaExtractor.h>
#include <memory>
#include <string_view>

namespace broadcast::speaker {
namespace {

std::atomic<unsigned> round_{0};
std::atomic<VoiceRing*> ring_{nullptr};
std::atomic<int> rate_{48000};
std::mutex mutex;
std::string problem_;
Worker& worker() { static auto* instance = new Worker; return *instance; }

// MP3 to single-channel samples.
speech::Sound decode(const std::string& file) {
    speech::Sound out;
    const std::unique_ptr<AMediaDataSource, decltype(&AMediaDataSource_delete)> source(AMediaDataSource_new(), AMediaDataSource_delete);
    AMediaDataSource_setUserdata(source.get(), const_cast<std::string*>(&file));
    AMediaDataSource_setReadAt(source.get(), [](void* data, off64_t at, void* buffer, size_t size) -> ssize_t {
        const auto& all = *static_cast<std::string*>(data);
        if (at < 0 || static_cast<std::size_t>(at) >= all.size()) return -1;
        return static_cast<ssize_t>(all.copy(static_cast<char*>(buffer), size, static_cast<std::size_t>(at)));
    });
    AMediaDataSource_setGetSize(source.get(), [](void* data) -> ssize_t { return static_cast<ssize_t>(static_cast<std::string*>(data)->size()); });
    AMediaDataSource_setClose(source.get(), [](void*) {});
    const std::unique_ptr<AMediaExtractor, decltype(&AMediaExtractor_delete)> extractor(AMediaExtractor_new(), AMediaExtractor_delete);
    if (AMediaExtractor_setDataSourceCustom(extractor.get(), source.get()) != AMEDIA_OK || AMediaExtractor_getTrackCount(extractor.get()) == 0) return out;
    AMediaExtractor_selectTrack(extractor.get(), 0);
    const std::unique_ptr<AMediaFormat, decltype(&AMediaFormat_delete)> format(AMediaExtractor_getTrackFormat(extractor.get(), 0), AMediaFormat_delete);
    const char* type = nullptr;
    int channels = 1;
    AMediaFormat_getInt32(format.get(), AMEDIAFORMAT_KEY_SAMPLE_RATE, &out.rate);
    AMediaFormat_getInt32(format.get(), AMEDIAFORMAT_KEY_CHANNEL_COUNT, &channels);
    if (!AMediaFormat_getString(format.get(), AMEDIAFORMAT_KEY_MIME, &type) || !std::string_view(type).starts_with("audio/")) return out;
    const std::unique_ptr<AMediaCodec, decltype(&AMediaCodec_delete)> codec(AMediaCodec_createDecoderByType(type), AMediaCodec_delete);
    if (!codec || AMediaCodec_configure(codec.get(), format.get(), nullptr, nullptr, 0) != AMEDIA_OK || AMediaCodec_start(codec.get()) != AMEDIA_OK) return out;
    bool fed = false;
    for (int idle = 0; idle < 200;) {
        if (!fed) if (const auto index = AMediaCodec_dequeueInputBuffer(codec.get(), 5000); index >= 0) {
            size_t capacity = 0;
            auto* buffer = AMediaCodec_getInputBuffer(codec.get(), static_cast<size_t>(index), &capacity);
            const auto size = AMediaExtractor_readSampleData(extractor.get(), buffer, capacity);
            fed = size < 0;
            AMediaCodec_queueInputBuffer(codec.get(), static_cast<size_t>(index), 0, static_cast<size_t>(std::max<ssize_t>(size, 0)), static_cast<std::uint64_t>(std::max<std::int64_t>(0, AMediaExtractor_getSampleTime(extractor.get()))), fed ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0);
            AMediaExtractor_advance(extractor.get());
        }
        AMediaCodecBufferInfo info{};
        const auto index = AMediaCodec_dequeueOutputBuffer(codec.get(), &info, 5000);
        if (index < 0) { ++idle; continue; }
        idle = 0;
        size_t capacity = 0;
        const auto* samples = reinterpret_cast<const std::int16_t*>(AMediaCodec_getOutputBuffer(codec.get(), static_cast<size_t>(index), &capacity) + info.offset);
        for (int i = 0; i < info.size / 2; i += channels) out.samples.push_back(samples[i]);
        AMediaCodec_releaseOutputBuffer(codec.get(), static_cast<size_t>(index), false);
        if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) break;
    }
    AMediaCodec_stop(codec.get());
    return out;
}

bool play(const std::vector<float>& samples, int rate, bool stream, unsigned round) {
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK) return false;
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setChannelCount(builder, 1);
    AAudioStreamBuilder_setSampleRate(builder, rate);
    AAudioStreamBuilder_setUsage(builder, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(builder, AAUDIO_CONTENT_TYPE_SPEECH);
    AAudioStream* output = nullptr;
    const auto opened = AAudioStreamBuilder_openStream(builder, &output);
    AAudioStreamBuilder_delete(builder);
    if (opened != AAUDIO_OK) return false;
    bool working = AAudioStream_requestStart(output) == AAUDIO_OK;
    const auto block = static_cast<std::size_t>(rate / 50);
    for (std::size_t at = 0; working && at < samples.size() && round_ == round; at += block) {
        const auto count = std::min(block, samples.size() - at);
        working = AAudioStream_write(output, samples.data() + at, static_cast<std::int32_t>(count), 1'000'000'000) >= 0; // Waits until there is room: sets the pace.
        if (auto* ring = ring_.load(); ring && stream) ring->push({samples.data() + at, count});
    }
    if (round_ == round && working) { // So the end is not cut off.
        AAudioStream_requestStop(output);
        aaudio_stream_state_t state = AAUDIO_STREAM_STATE_STOPPING;
        AAudioStream_waitForStateChange(output, state, &state, 1'000'000'000);
    }
    AAudioStream_close(output);
    return working;
}

}

void streamTo(VoiceRing* ring, int rate) {
    ring_ = ring;
    if (rate > 0) rate_ = rate;
}

void say(const std::string& text, const SpeechSettings& settings) {
    const auto round = round_.load();
    worker().post([text, settings, round] {
        if (round_ != round) return;
        const auto response = java::http({"GET", "https://translate.google.com/translate_tts?ie=UTF-8&client=tw-ob&tl=" + youtube::detail::percent(settings.language) + "&q=" + youtube::detail::percent(text), {}, {}, {}, "Mozilla/5.0"});
        const auto sound = response.status == 200 ? decode(response.body) : speech::Sound{};
        const int rate = rate_;
        std::string error = response.status == 0 ? "No connection to read the chat" : response.status != 200 ? "The voice service answered " + std::to_string(response.status) : sound.samples.empty() ? "The voice could not be decoded" : "";
        if (error.empty() && round_ == round && !play(speech::resample(speech::stretch(sound, settings.rate), rate, settings.volume), rate, settings.inStream, round)) error = "The audio output could not be opened";
        if (!error.empty()) LOG_ERROR("Voice: %s", error.c_str());
        std::lock_guard lock(mutex);
        problem_ = error;
    }, 4);
}

void silence() { ++round_; worker().clear(); }
std::string problem() { std::lock_guard lock(mutex); return problem_; }

}
