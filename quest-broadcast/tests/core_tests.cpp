// PC tests of the portable part. They touch neither Unity, Android nor the network.
#include "live_watch.hpp"
#include "audio_clock.hpp"
#include "chat.hpp"
#include "crop.hpp"
#include "flv.hpp"
#include "frame_pacer.hpp"
#include "quick_panel.hpp"
#include "request_board.hpp"
#include "stabilizer.hpp"
#include "follow.hpp"
#include "requests.hpp"
#include "rtmp.hpp"
#include "send_queue.hpp"
#include "settings.hpp"
#include "speech.hpp"
#include "spsc_queue.hpp"
#include "storage.hpp"
#include "ducker.hpp"
#include "frame_guard.hpp"
#include "svg_path.hpp"
#include "templates.hpp"
#include "utf.hpp"
#include "voice_ring.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace broadcast;

static int failures = 0;
#define CHECK(condition) do { if (!(condition)) { ++failures; std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); } } while (false)

// Frames taken in ten seconds from a headset at `hz`.
static int taken(int hz, int fps) {
    FramePacer pacer(fps);
    const std::int64_t period = 1'000'000'000LL / hz;
    int frames = 0;
    for (int i = 0; i < hz * 10; ++i) frames += pacer.take(i * period, period);
    return frames;
}

static Packet video(bool keyframe, std::size_t size) { return {Packet::Kind::Video, keyframe, 0, std::vector<std::uint8_t>(size)}; }
static Packet audio(std::size_t size) { return {Packet::Kind::Audio, false, 0, std::vector<std::uint8_t>(size)}; }

int main() {
    CHECK(taken(90, 30) == 300);
    CHECK(taken(120, 60) == 600);
    CHECK(taken(120, 30) == 300);
    CHECK(taken(72, 30) >= 299 && taken(72, 30) <= 301);
    { // After a one-second stall there is no burst.
        FramePacer pacer(30);
        const std::int64_t period = 11'111'111;
        CHECK(pacer.take(0, period));
        CHECK(pacer.take(1'000'000'000, period));
        CHECK(!pacer.take(1'000'000'000 + period, period));
    }
    { // The ring keeps the order between two threads and rejects when full.
        SpscQueue<int, 2> queue;
        CHECK(queue.push(1) && queue.push(2) && !queue.push(3));
        CHECK(queue.pop() == 1 && queue.pop() == 2 && !queue.pop());
        SpscQueue<int, 3> shared;
        bool ordered = true;
        std::thread consumer([&] {
            for (int expected = 0; expected < 100000;) {
                if (const auto value = shared.pop()) ordered = ordered && *value == expected++;
                else std::this_thread::yield();
            }
        });
        for (int i = 0; i < 100000;) { if (shared.push(i)) ++i; else std::this_thread::yield(); }
        consumer.join();
        CHECK(ordered);
    }
    { // H.264 Annex-B to FLV tags.
        const flv::Bytes stream{0, 0, 0, 1, 0x67, 0x64, 0x00, 0x1F, 0, 0, 0, 1, 0x68, 0xEE, 0, 0, 1, 0x65, 0x88, 0x84};
        const auto units = flv::splitAnnexB(stream);
        CHECK(units.size() == 3);
        CHECK(units.size() == 3 && units[0].size() == 4 && units[1].size() == 2 && units[2].size() == 3);
        const auto frame = flv::videoFrame(Codec::H264, stream);
        CHECK(frame.keyframe);
        CHECK((frame.body == flv::Bytes{0x17, 1, 0, 0, 0, 0, 0, 0, 3, 0x65, 0x88, 0x84}));
        const flv::Bytes config(stream.begin(), stream.begin() + 14);
        CHECK((flv::videoHeader(Codec::H264, config) == flv::Bytes{0x17, 0, 0, 0, 0, 1, 0x64, 0, 0x1F, 0xFF, 0xE1, 0, 4, 0x67, 0x64, 0, 0x1F, 1, 0, 2, 0x68, 0xEE}));
        CHECK(flv::videoHeader(Codec::H264, flv::Bytes{0, 0, 1, 0x67, 0, 0, 1, 0x68, 0xEE}).empty());
        CHECK(flv::videoHeader(Codec::Hevc, config).empty());
        CHECK(flv::videoFrame(Codec::H264, flv::Bytes{0, 0, 1, 0x68, 0xEE}).body.empty());
        CHECK(flv::videoFrame(Codec::H264, flv::Bytes{}).body.empty());
        CHECK((flv::audioHeader(flv::Bytes{0x11, 0x90}) == flv::Bytes{0xAF, 0, 0x11, 0x90}));
        CHECK((flv::audioFrame(flv::Bytes{0x21}) == flv::Bytes{0xAF, 1, 0x21}));
    }
    { // HEVC and AV1 in Enhanced RTMP. ffmpeg checks the whole hvcC in rtmp_tests.py.
        CHECK((flv::videoFrame(Codec::Hevc, flv::Bytes{0, 0, 1, 0x26, 1, 0xAA}).body == flv::Bytes{0x93, 'h', 'v', 'c', '1', 0, 0, 0, 3, 0x26, 1, 0xAA}));
        CHECK((flv::videoFrame(Codec::Hevc, flv::Bytes{0, 0, 1, 0x02, 1, 0xAA}).body[0] == 0xA3));
        CHECK(flv::videoHeader(Codec::Hevc, flv::Bytes{0, 0, 1, 0x40, 1, 0, 0, 1, 0x42, 1, 1, 0, 0, 1, 0x44, 1, 1}).empty()); // Truncated SPS.
        // Temporal delimiter (type 2) out; the rest, unchanged.
        const auto av1 = flv::videoFrame(Codec::Av1, flv::Bytes{0x12, 0, 0x32, 2, 7, 8}, true);
        CHECK((av1.keyframe && av1.body == flv::Bytes{0x91, 'a', 'v', '0', '1', 0x32, 2, 7, 8}));
        CHECK(flv::videoFrame(Codec::Av1, flv::Bytes{0x32, 200, 7}).body.empty()); // False length.
        CHECK((flv::videoHeader(Codec::Av1, flv::Bytes{0x81, 5, 0x0C, 0}) == flv::Bytes{0x90, 'a', 'v', '0', '1', 0x81, 5, 0x0C, 0}));
    }
    { // Always the most modern codec that headset and destination support; H.264 as last resort.
        using List = std::vector<Codec>;
        CHECK((candidates(CodecChoice::Auto, {true, true}) == List{Codec::Av1, Codec::Hevc, Codec::H264}));
        CHECK((candidates(CodecChoice::Auto, {}) == List{Codec::H264}));
        CHECK((candidates(CodecChoice::Hevc, {true, true}) == List{Codec::Hevc, Codec::H264}));
        CHECK((candidates(CodecChoice::Av1, {true, false}) == List{Codec::Hevc, Codec::H264}));
        CHECK((candidates(CodecChoice::H264, {true, true}) == List{Codec::H264}));
        CHECK(isSoftwareEncoder("c2.android.av1.encoder") && isSoftwareEncoder("OMX.google.h264.encoder") && isSoftwareEncoder(""));
        CHECK(!isSoftwareEncoder("c2.qti.hevc.encoder"));
        CHECK(knownCodecs("a.rtmps.youtube.com").av1 && !knownCodecs("youtube.com.example").hevc);
    }
    { // The crop stays centred on the optical axis and with the requested ratio.
        const Fov fov{-1.25f, 0.9f, -1.1f, 1.0f};
        const auto crop = cropFor(fov, 16.f / 9, 120);
        const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
        CHECK(near(crop.u + crop.width / 2, 1.25f / 2.15f) && near(crop.v + crop.height / 2, 1.1f / 2.1f));
        CHECK(near(crop.u + crop.width, 1) && crop.u > 0 && crop.v > 0 && crop.v + crop.height < 1);
        CHECK(near(crop.width * 2.15f / (crop.height * 2.1f), 16.f / 9));
        const auto narrow = cropFor(fov, 16.f / 9, 40);
        CHECK(near(std::fabs(narrow.height) * 2.0f, 2 * std::tan(20 * crop_detail::radians) / std::fabs(fov.up - fov.down) * 2.0f));
        CHECK(near(visibleFov(fov, 16.f / 9, 40, 0), 40) && visibleFov(fov, 16.f / 9, 120, 0) < 120);
        const auto raised = cropFor(fov, 16.f / 9, 40, 10);
        CHECK(raised.v > narrow.v && near(raised.height, narrow.height));
        const auto edge = cropFor(fov, 16.f / 9, 60, 20); // It never goes outside the image.
        CHECK(edge.v >= 0 && edge.v + edge.height <= 1.0001f && edge.u >= 0 && edge.height > 0.1f);
        const auto flipped = cropFor({-1.25f, 0.9f, 1.0f, -1.1f}, 16.f / 9, 120);
        CHECK(flipped.height < 0 && near(flipped.v + flipped.height / 2, 1.0f / 2.1f));
        CHECK(near(cropFor({}, 16.f / 9, 120).width, 1)); // No data: the whole image.
    }
    { // RTMP destination and commands. rtmp_tests.py tests the full conversation against ffmpeg.
        const auto target = rtmp::parseTarget("rtmps://a.rtmps.youtube.com/live2/", "secret-key");
        CHECK(target && target->tls && target->port == 443 && target->app == "live2" && target->host == "a.rtmps.youtube.com");
        CHECK(rtmp::parseTarget("rtmp://h:19350/a/b?c=1", "k")->port == 19350);
        CHECK(!rtmp::parseTarget("rtmp://h:1x/a", "k") && !rtmp::parseTarget("rtmp://h", "k") && !rtmp::parseTarget("http://h/a", "k"));

        flv::Bytes encoded;
        amf::write(encoded, amf::Value::object({{"a", 1.5}, {"b", amf::Value::array({"x", true})}, {"c", amf::Value()}}));
        const auto decoded = amf::Reader(encoded).read();
        CHECK(decoded.find("a")->number == 1.5 && decoded.find("b")->fields[0].second.text == "x" && decoded.find("c"));
        for (std::size_t size = 0; size < encoded.size(); ++size) amf::Reader(flv::View(encoded).first(size)).read(); // Truncated: it does not go out of bounds.
        const flv::Bytes nested(5000, 3);
        amf::Reader(nested).read();

        // Fake server that answers byte by byte.
        const auto reply = [](std::initializer_list<amf::Value> values) {
            flv::Bytes body, out{3, 0, 0, 0};
            for (const auto& value : values) amf::write(body, value);
            flv::number(out, static_cast<std::uint32_t>(body.size()), 3);
            out.insert(out.end(), {20, 0, 0, 0, 0});
            for (std::size_t at = 0; at < body.size(); at += 128) {
                if (at) out.push_back(0xC3);
                flv::append(out, flv::View(body).subspan(at, std::min<std::size_t>(128, body.size() - at)));
            }
            return out;
        };
        const auto feed = [](rtmp::Session& session, const flv::Bytes& data) { for (const auto byte : data) session.receive({&byte, 1}); };
        const auto connected = [&](std::string_view host, const amf::Value& properties) {
            rtmp::Session session({false, std::string(host), "live", "secret-key", 1935});
            CHECK(session.takeOutput().size() == 1537);
            flv::Bytes hello(1 + 2 * 1536, 0);
            hello[0] = 3;
            feed(session, hello);
            CHECK(session.state() == rtmp::Session::State::Connecting);
            feed(session, reply({"_result", 1, properties, amf::Value::object({{"level", "status"}, {"code", "NetConnection.Connect.Success"}})}));
            feed(session, reply({"_result", 4, amf::Value(), 1}));
            CHECK(session.state() == rtmp::Session::State::Publishing);
            return session;
        };
        auto session = connected("server.invalid", amf::Value::object({{"videoFourCcInfoMap", amf::Value::object({{"hvc1", 4}, {"av01", 2}})}}));
        CHECK(session.codecs().hevc && !session.codecs().av1); // Only encoding is not enough to receive.
        CHECK(!connected("server.invalid", amf::Value()).codecs().hevc);
        CHECK(connected("a.rtmps.youtube.com", amf::Value()).codecs().av1);
        feed(session, reply({"onStatus", 0, amf::Value(), amf::Value::object({{"level", "status"}, {"code", "NetStream.Publish.Start"}})}));
        CHECK(session.state() == rtmp::Session::State::Live);
        session.takeOutput();
        session.sendVideo(0x01000000, flv::Bytes(5000, 9)); // More than 4 h 39 min: extended timestamp on every chunk.
        const auto sent = session.takeOutput();
        CHECK(sent.size() == 12 + 4 + 4096 + 1 + 4 + 904);
        CHECK(sent.size() > 4117 && sent[1] == 0xFF && sent[12] == 1 && sent[4112] == 0xC6 && sent[4113] == 1);
        feed(session, {2, 0, 0, 0, 0, 0, 6, 4, 0, 0, 0, 0, 0, 6, 1, 2, 3, 4}); // Ping.
        const auto pong = session.takeOutput();
        CHECK(pong.size() == 18 && pong[13] == 7 && pong[17] == 4);
        feed(session, reply({"onStatus", 0, amf::Value(), amf::Value::object({{"level", "error"}, {"code", "NetStream.Publish.BadName"}, {"description", "secret-key in use"}})}));
        CHECK(session.state() == rtmp::Session::State::Failed && session.error() == "NetStream.Publish.BadName: *** in use");
        rtmp::Session hostile({false, "h", "a", "k", 1935});
        flv::Bytes noise(20000);
        std::minstd_rand random;
        for (auto& byte : noise) byte = static_cast<std::uint8_t>(random());
        noise[0] = 3;
        hostile.receive(noise);
    }
    { // With the network stuck, video is dropped, not audio, and a keyframe is awaited.
        SendQueue queue(100);
        CHECK(queue.push(video(true, 40)));
        CHECK(queue.push(audio(10)));
        CHECK(queue.push(video(false, 40)));
        CHECK(!queue.push(video(false, 40)));
        CHECK(queue.push(video(false, 10))); // Silently discarded.
        CHECK(queue.push(video(true, 40)));
        const auto first = queue.pop();
        CHECK(first && first->kind == Packet::Kind::Audio);
        const auto second = queue.pop();
        CHECK(second && second->kind == Packet::Kind::Video && second->keyframe);
        CHECK(!queue.pop());
        SendQueue small(10);
        CHECK(!small.push(video(true, 50)));
        CHECK(small.pop().has_value());
    }
    { // With audio it is delivered in order even if video arrives later.
        SendQueue queue(1000, true);
        const auto at = [](Packet::Kind kind, std::uint32_t ms) { return Packet{kind, true, ms, {1}}; };
        for (const auto ms : {0u, 20u, 40u}) queue.push(at(Packet::Kind::Audio, ms));
        queue.push(at(Packet::Kind::Video, 0));
        queue.push(at(Packet::Kind::Video, 33));
        std::vector<std::uint32_t> order;
        while (const auto packet = queue.pop()) order.push_back(packet->ms);
        CHECK((order == std::vector<std::uint32_t>{0, 0, 20, 33, 40}));
        queue.push(at(Packet::Kind::Audio, 50));
        queue.restart();
        CHECK(!queue.pop() && queue.pressure() == 0);
        queue.push({Packet::Kind::Video, false, 60, {1}}); // Not a keyframe: no good to start with.
        CHECK(!queue.pop());
    }
    { // The audio clock follows the headset's without jumps, and is realigned after a pause.
        AudioClock clock(48000);
        std::int64_t now = 1'000'000'000, previous = 0, largest = 0, last = 0;
        for (int i = 0; i < 200000; ++i) { // More than an hour with a clock 100 ppm slower.
            last = clock.stamp(now + i % 7 * 1'000'000, 1024);
            if (i) largest = std::max(largest, std::abs(last - previous - 21'333'333));
            previous = last;
            now += 21'335'466;
        }
        CHECK(largest < 200'000 && std::abs(last - now) < 40'000'000);
        CHECK(clock.stamp(now + 5'000'000'000, 1024) == now + 5'000'000'000);
    }
    {
        Bitrate bitrate(4000, 1500);
        CHECK(bitrate.congested(0) == 3000);
        CHECK(bitrate.congested(100) == 3000); // The same stall does not count twice.
        for (int i = 1; i < 10; ++i) bitrate.congested(i * 3000);
        CHECK(bitrate.current() == 1500);
        CHECK(bitrate.healthy(28000) == 1500);
        CHECK(bitrate.healthy(60000) == 1900);
    }
    { // Templates and YouTube limits.
        const Moment moment{2026, 12, 27, 0, 9, 5};
        CHECK(broadcastTitle("{day} {date} {time} #{session}", moment, 3) == "Sunday 27/12/2026 09:05 #3");
        CHECK(expand("{month} {year} {none} {unclosed", moment, 1) == "December 2026 {none} {unclosed");
        CHECK(broadcastTitle("<a>\nb", moment, 1) == "a b");
        CHECK(broadcastTitle("", moment, 1) == "Beat Saber");
        std::string accents;
        for (int i = 0; i < 150; ++i) accents += "ñ";
        CHECK(broadcastTitle(accents, moment, 1).size() == 200); // 100 characters of 2 bytes.
        CHECK(broadcastDescription("one\ntwo{break}three", moment, 1) == "one\ntwo\nthree");
        const auto standard = broadcastDescription(Settings{}.description, moment, 1);
        CHECK(standard.find("Live on Sunday 27/12/2026, started at 09:05.\n") != std::string::npos && standard.find('{') == std::string::npos);
        CHECK(broadcastTitle("a{break}b", moment, 1) == "a b");
    }
    { // Cautious default settings and RTMP validation.
        Settings settings;
        CHECK(!settings.autoStart && settings.privacy == Privacy::Private);
        CHECK(std::string(apiName(Privacy::Unlisted)) == "unlisted");
        settings.video.sanitize();
        CHECK(settings.audioKbps == 384);
        CHECK(settings.video.height == 720 && settings.video.fps == 30 && settings.video.bitrateKbps(Codec::Hevc) == 4000 && settings.video.bitrateKbps(Codec::H264) == 6000);
        settings.video.preset = Preset::Quality; settings.video.kbps = 1234; settings.sanitize();
        CHECK(settings.video.fps == 60 && settings.video.kbps == 0); // A preset rules over individual values.
        settings.video.preset = Preset::Custom; settings.video.height = 900; settings.video.fps = 90; settings.video.kbps = 99999;
        settings.video.keyframeSeconds = 9; settings.video.fov = NAN; settings.chat.menu.width = NAN; settings.camera.y = 99; settings.requests.perUser = -4; settings.sanitize();
        CHECK(settings.video.height == 1080 && settings.video.width == 1920 && settings.video.fps == 60 && settings.video.bitrateKbps(Codec::Av1) == 20000);
        CHECK(settings.video.keyframeSeconds == 4 && settings.video.fov == 70);
        CHECK(settings.chat.menu.width == ChatSettings{}.menu.width && settings.camera.y == 2.2f && settings.requests.perUser == 1);
        CHECK(!settings.voice.openMicrophone); // The microphone never opens without being asked.
        CHECK(!rtmpProblem("", "").empty() && !rtmpProblem("http://x/a", "k").empty() && rtmpProblem("rtmps://x/live", "abc").empty());
        CHECK(sendsKeyInClear("rtmp://x/a") && !sendsKeyInClear("rtmps://x/a"));
        CHECK(rtmpProblem("rtmps://x/live", "a b").find("a b") == std::string::npos);
    }
    { // Settings and secrets: saved and read the same; a broken file changes nothing.
        Settings settings;
        settings.privacy = Privacy::Unlisted; settings.video.codec = CodecChoice::Hevc; settings.title = "Year «n» \"x\""; settings.session = 7; settings.video.fov = 55; settings.camera.mode = CameraMode::Fixed; settings.chat.channel = "@ünïcode"; settings.quick.place.x = -2;
        Settings copy;
        CHECK(storage::parse(storage::serialize(settings), copy) && storage::serialize(copy) == storage::serialize(settings));
        CHECK(!storage::parse("{\"title\": ", copy) && copy.session == 7);
        CHECK(storage::parse("{\"privacy\": \"another\", \"fps\": \"x\", \"session\": 1.5}", copy) && copy.privacy == Privacy::Unlisted);

        storage::Secrets secrets;
        CHECK(!storage::import("abcd-1234-efgh\r\n", secrets, copy).empty() && copy.destination == Destination::Rtmp && secrets.key == "abcd-1234-efgh" && secrets.url.starts_with("rtmps://"));
        CHECK(!storage::import("\xEF\xBB\xBF{\"installed\":{\"client_id\":\"id\",\"client_secret\":\"s\"}}", secrets, copy).empty() && copy.destination == Destination::YouTube && secrets.account.ownProject());
        CHECK(!storage::import("{\"url\":\"rtmp://home/live\",\"key\":\"k\"}", secrets, copy).empty() && secrets.url == "rtmp://home/live");
        CHECK(!storage::import("{\"channel\":\"@other\"}", secrets, copy).empty() && copy.chat.channel == "@other" && secrets.key == "k");
        CHECK(storage::import("{\"channel\":\"@bad\",\"key\":\"alone\"}", secrets, copy).empty() && copy.chat.channel == "@other" && secrets.key == "k");
        CHECK(storage::import("two words", secrets, copy).empty() && storage::import("{}", secrets, copy).empty() && secrets.key == "k");
        storage::Secrets restored;
        storage::parse(storage::serialize(secrets), restored);
        CHECK(restored.account.clientId == "id" && restored.key == "k");
    }
    { // YouTube: sign-in, creation, resuming and errors, with fake responses.
        using namespace youtube;
        Account account{"id", "secret", {}, {}};
        std::vector<Request> sent;
        std::vector<Response> replies;
        Client client([&](const Request& request) { sent.push_back(request); if (replies.empty()) return Response{}; auto reply = replies.front(); replies.erase(replies.begin()); return reply; }, account);
        replies = {{200, R"({"device_code":"d&1","user_code":"ABC-DEF","verification_url":"https://www.google.com/device","interval":3})"},
            {428, R"({"error":"authorization_pending"})"}, {}, {403, R"({"error":"slow_down"})"}, {200, R"({"access_token":"a","refresh_token":"r"})"}};
        const auto login = client.beginLogin();
        CHECK(login && login->userCode == "ABC-DEF" && login->interval == 3);
        CHECK(client.pollLogin(*login) == LoginStep::Waiting && client.pollLogin(*login) == LoginStep::Waiting);
        CHECK(client.pollLogin(*login) == LoginStep::SlowDown && client.pollLogin(*login) == LoginStep::Done && account.signedIn());
        CHECK(sent[1].body.find("device_code=d%261") != std::string::npos);

        Settings settings;
        const Response token{200, R"({"access_token":"access"})"}, nothing{200, R"({"items":[]})"};
        const Response created{200, R"({"id":"flow","cdn":{"ingestionInfo":{"rtmpsIngestionAddress":"rtmps://a.rtmps.youtube.com/live2","streamName":"streamkey"}}})"};
        const Response existing{200, R"({"items":[{"id":"flow","cdn":{"ingestionInfo":{"rtmpsIngestionAddress":"rtmps://a.rtmps.youtube.com/live2","streamName":"streamkey"}}}]})"};
        sent.clear();
        replies = {token, created, nothing, nothing, {200, R"({"id":"broadcast","status":{"privacyStatus":"private"}})"}, {200, "{}"}};
        auto ingest = client.prepare(settings, "Title \"1\"", "line\nanother", "2026-12-27T10:00:00Z");
        CHECK(ingest && ingest->broadcastId == "broadcast" && ingest->key == "streamkey" && account.streamId == "flow" && client.error().empty());
        CHECK(sent.size() == 6 && sent[4].token == "access" && sent[5].url.ends_with("liveBroadcasts/bind?part=id&id=broadcast&streamId=flow"));
        rapidjson::Document body;
        CHECK(sent.size() == 6 && !body.Parse(sent[4].body.c_str()).HasParseError() && detail::text(body, {"snippet", "title"}) == "Title \"1\"" && detail::text(body, {"status", "privacyStatus"}) == "private" && detail::text(body, {"snippet", "categoryId"}) == "20" && sent[4].body.find("\"selfDeclaredMadeForKids\":false") != std::string::npos && detail::text(body, {"snippet", "description"}) == "line\nanother");
        // After a crash it resumes the open broadcast, without creating another one.
        replies = {token, existing, {200, R"({"items":[{"id":"foreign","contentDetails":{"boundStreamId":"other"}},{"id":"open","contentDetails":{"boundStreamId":"flow"}}]})"}};
        ingest = client.prepare(settings, "t", "d", "x");
        CHECK(ingest && ingest->broadcastId == "open" && replies.empty());
        // Google may force "private" on unaudited projects: the user must be told.
        settings.privacy = Privacy::Public;
        replies = {token, existing, nothing, nothing, {200, R"({"id":"b","status":{"privacyStatus":"private"}})"}, {200, "{}"}};
        CHECK(client.prepare(settings, "t", "d", "x") && !client.error().empty());
        replies = {token, existing, nothing, nothing, {403, R"({"error":{"errors":[{"reason":"liveStreamingNotEnabled"}]}})"}};
        CHECK(!client.prepare(settings, "t", "d", "x") && client.error().find("24 hours") != std::string::npos);
        replies = {{200, "not json"}};
        CHECK(!client.prepare(settings, "t", "d", "x"));
        replies = {{400, R"({"error":"invalid_grant"})"}};
        CHECK(!client.prepare(settings, "t", "d", "x") && !account.signedIn());
    }
    { // Without your own project: the sign-in server provides the credentials.
        using namespace youtube;
        CHECK(detail::serverAddress("\r\n# comment\r\n  https://login.example.org/quest  \r\nhttps://other.example.org\r\n") == "https://login.example.org/quest/");
        CHECK(detail::serverAddress("https://login.example.org/") == "https://login.example.org/");
        for (const char* bad : {"", "# nothing yet\n", "http://login.example.org", "https://a b.example.org", "https://google.com@example.org", "https://example.org/?x=1", "<html>"})
            CHECK(detail::serverAddress(bad).empty());
        Account account;
        std::vector<Request> sent;
        std::vector<Response> replies;
        Client client([&](const Request& request) { sent.push_back(request); if (replies.empty()) return Response{}; auto reply = replies.front(); replies.erase(replies.begin()); return reply; }, account);
        replies = {{200, "# no server yet\n"}};
        CHECK(!client.beginLogin() && client.error().find("available") != std::string::npos && sent.size() == 1 && sent[0].method == "GET");
        sent.clear();
        replies = {{200, "https://login.example.org\n"}, {200, R"({"device_code":"d","user_code":"ABC-DEF","verification_url":"https://www.google.com/device","interval":5})"},
            {502, "<html>down</html>"}, {429, R"({"error":"rate_limit_exceeded"})"}, {200, R"({"access_token":"a","refresh_token":"r"})"}};
        const auto login = client.beginLogin();
        CHECK(login && account.server == "https://login.example.org/");
        CHECK(login && client.pollLogin(*login) == LoginStep::Waiting && client.pollLogin(*login) == LoginStep::SlowDown && client.pollLogin(*login) == LoginStep::Done && account.signedIn());
        CHECK(sent.size() == 5 && sent[1].url == "https://login.example.org/device/code" && sent[4].url == "https://login.example.org/token");
        for (const auto& request : sent) CHECK(request.body.find("client_") == std::string::npos);
        // The session is saved with its server and renewed there, without asking again where it is.
        storage::Secrets saved, restored;
        saved.account = account;
        storage::parse(storage::serialize(saved), restored);
        CHECK(restored.account.signedIn() && restored.account.server == account.server);
        sent.clear();
        replies = {{530, "tunnel error"}};
        CHECK(!client.prepare(Settings{}, "t", "d", "x") && client.error().find("not responding") != std::string::npos && account.signedIn());
        CHECK(sent.size() == 1 && sent[0].url == "https://login.example.org/token" && sent[0].body == "refresh_token=r&grant_type=refresh_token");
        replies = {{401, R"({"error":"invalid_client"})"}};
        CHECK(!client.prepare(Settings{}, "t", "d", "x") && client.error().find("misconfigured") != std::string::npos);
        // With your own project it talks to Google and the secret goes through nobody else.
        Account own{"id", "secret", "r", {}, "https://login.example.org/"};
        Client direct([&](const Request& request) { sent.push_back(request); return Response{}; }, own);
        sent.clear();
        CHECK(!direct.prepare(Settings{}, "t", "d", "x") && sent.size() == 1 && sent[0].url == "https://oauth2.googleapis.com/token" && sent[0].body == "client_id=id&client_secret=secret&refresh_token=r&grant_type=refresh_token");
    }
    { // Frame protection: only triggers if frames are missing persistently.
        FrameGuard guard;
        const auto run = [&](float rate, float seconds) { bool slow = false; for (int i = 0; i < rate * seconds; ++i) slow |= guard.slow(1 / rate, 72); return slow; };
        CHECK(!run(72, 20));
        CHECK(!guard.slow(1.5f, 72) && !run(7, 1) && !run(31, 1) && !run(70, 1) && !run(72, 20)); // This is how a song loads.
        CHECK(!run(60, 0.9f) && !run(72, 5)); // A short dip.
        CHECK(run(60, 5));
        guard.reset();
        CHECK(!run(36, 2.5f) && run(36, 4));
        guard.reset();
        CHECK(!run(72, 10) && !run(69, 1) && !run(66, 1) && !run(72, 5)); // Two bad seconds are not enough.
        // The camera gets lighter, down to a limit, and never gives up the view.
        CHECK(CameraEffort::of(0, 60).fps == 60 && CameraEffort::of(1, 60).fps == 30 && CameraEffort::of(1, 60).scale == 1 && CameraEffort::of(2, 60).samples == 1);
        CHECK(CameraEffort::lighter(0, 60) == 1 && CameraEffort::lighter(1, 60) == 2 && CameraEffort::lighter(2, 60) == 2 && CameraEffort::lighter(0, 30) == 2);
    }
    { // Stream that YouTube does not open: reconnect only once, and never if it was already seen.
        using Step = LiveWatch::Step;
        LiveWatch never;
        CHECK(never.update(false, true, 100, true) == Step::None && never.update(false, true, 174, true) == Step::None && never.update(false, true, 175, true) == Step::Renew);
        CHECK(never.update(false, true, 230, true) == Step::None && never.update(false, true, 235, true) == Step::Never && never.update(false, true, 900, true) == Step::Never);
        LiveWatch ended;
        CHECK(ended.update(true, false, 0, true) == Step::None && ended.update(false, true, 10, true) == Step::None && ended.update(false, true, 55, true) == Step::Ended && ended.update(false, true, 999, true) == Step::Ended);
        CHECK(ended.update(true, false, 1000, true) == Step::None);
        LiveWatch offline; // Without an answer from YouTube nothing is known: the count starts over.
        CHECK(offline.update(false, true, 0, true) == Step::None && offline.update(false, false, 70, true) == Step::None && offline.update(false, true, 80, true) == Step::None && offline.update(false, true, 154, true) == Step::None);
        LiveWatch other; // Another server: only a warning.
        CHECK(other.update(false, true, 0, false) == Step::None && other.update(false, true, 60, false) == Step::Never);
    }
    { // Chat: where it comes from.
        using chat::parseSource;
        CHECK(parseSource(" @Name ").page == "https://www.youtube.com/@Name/live" && parseSource("Name").page == "https://www.youtube.com/@Name/live");
        CHECK(parseSource("https://www.youtube.com/@Name/streams?x=1").page == "https://www.youtube.com/@Name/live");
        CHECK(parseSource("youtube.com/channel/UC1234567890123456789012").page == "https://www.youtube.com/channel/UC1234567890123456789012/live");
        CHECK(parseSource("https://www.youtube.com/watch?v=abcdefghijk&t=3").video == "abcdefghijk" && parseSource("https://youtu.be/abcdefghijk?si=x").video == "abcdefghijk");
        CHECK(parseSource("https://youtube.com/live/abcdefghijk").video == "abcdefghijk" && parseSource("https://studio.youtube.com/video/abcdefghijk/livestreaming").video == "abcdefghijk");
        CHECK(parseSource("").page.empty() && parseSource("@").page.empty() && parseSource("https://another.web/x").page.empty());
    }
    { // Chat: connection, messages and reconnection with fake responses shaped like the real ones.
        std::vector<youtube::Request> sent;
        std::vector<youtube::Response> replies;
        chat::Client client([&](const youtube::Request& request) { sent.push_back(request); if (replies.empty()) return youtube::Response{}; auto reply = replies.front(); replies.erase(replies.begin()); return reply; });
        const auto live = [](const char* token, const std::string& actions) {
            return youtube::Response{200, std::string(R"({"continuationContents":{"liveChatContinuation":{"continuations":[{"invalidationContinuationData":{"continuation":")") + token + R"(","timeoutMs":10000}}],"actions":[)" + actions + "]}}}"};
        };
        const auto textMessage = [](const char* id, const char* time, const char* body) {
            return std::string(R"({"clickTrackingParams":"x","addChatItemAction":{"item":{"liveChatTextMessageRenderer":{"id":")") + id + R"(","timestampUsec":")" + time + R"(","authorExternalChannelId":"UCa","authorName":{"simpleText":"@ana"},"authorPhoto":{"thumbnails":[{"url":"p32"},{"url":"p64"}]},"message":{"runs":[)" + body + "]}}}}}";
        };
        const std::string page = R"(<html>{"INNERTUBE_CLIENT_VERSION":"2.9"}<script>window["ytInitialData"] = {"contents":{"liveChatRenderer":{"x":"}\"{","header":{"liveChatHeaderRenderer":{"viewSelector":{"sortFilterSubMenuRenderer":{"subMenuItems":[{"continuation":{"reloadContinuationData":{"continuation":"top"}}},{"continuation":{"reloadContinuationData":{"continuation":"all"}}}]}}}},"continuations":[{"timedContinuationData":{"continuation":"top"}}]}}};</script>)";
        const youtube::Response redirect{200, R"({"endpoint":{"watchEndpoint":{"videoId":"abcdefghijk"}}})"};
        // A scheduled stream does not count: nobody sees the signal yet.
        replies = {redirect, {200, R"({"videoDetails":{"isUpcoming":true}})"}};
        CHECK(client.findLive(chat::parseSource("@Name")).empty() && client.absent() && client.error().find("scheduled") != std::string::npos);
        CHECK(sent.size() == 2 && sent[0].body.find("https://www.youtube.com/@Name/live") != std::string::npos && sent[1].url.ends_with("player?fields=videoDetails(isUpcoming)&prettyPrint=false"));
        replies = {redirect}; // Without a `player` answer it is taken as started.
        CHECK(client.findLive(chat::parseSource("@Name")) == "abcdefghijk" && !client.absent());
        sent.clear();
        replies = {redirect, {200, R"({"videoDetails":{}})"}, redirect};
        CHECK(client.findLive(chat::parseSource("@Name")) == "abcdefghijk" && client.findLive(chat::parseSource("@Name")) == "abcdefghijk" && sent.size() == 3);
        replies = {{200, R"({"endpoint":{"browseEndpoint":{}}})"}, {404, "{}"}};
        CHECK(client.findLive(chat::parseSource("@Name")).empty() && client.absent() && client.error().find("right now") != std::string::npos);
        CHECK(client.findLive(chat::parseSource("@Nobody")).empty() && !client.absent() && client.error().find("does not exist") != std::string::npos);
        replies = {{200, page}, live("c1", textMessage("m1", "100", R"({"text":"hello "},{"emoji":{"emojiId":"😀","image":{"thumbnails":[{"url":"//e/72.png"}],"accessibility":{"accessibilityData":{"label":"face"}}}}})"))};
        auto events = client.open("abcdefghijk");
        CHECK(events && events->size() == 1 && sent.back().body.find("\"all\"") != std::string::npos && sent.back().body.find("\"2.9\"") != std::string::npos);
        if (events && !events->empty()) {
            const auto& first = events->front().message;
            CHECK(first.old && first.author == "@ana" && first.photo == "p64" && first.runs.size() == 2 && first.runs[1].image == "https://e/72.png" && first.plain() == "hello ");
        }
        replies = {live("c2", textMessage("m2", "200", R"({"text":"!bsr 25f"})")
            + R"(,{"addChatItemAction":{"item":{"liveChatPaidMessageRenderer":{"id":"m3","timestampUsec":"201","authorName":{"simpleText":"@luis"},"authorBadges":[{"liveChatAuthorBadgeRenderer":{"icon":{"iconType":"MODERATOR"}}},{"liveChatAuthorBadgeRenderer":{"customThumbnail":{"thumbnails":[{"url":"b"}]}}}],"purchaseAmountText":{"simpleText":"5,00 €"},"headerBackgroundColor":4278239141,"headerTextColor":4278190080,"bodyBackgroundColor":4280150454,"bodyTextColor":4278190080}}}})"
            + R"(,{"addChatItemAction":{"item":{"liveChatMembershipItemRenderer":{"id":"m4","timestampUsec":"202","authorName":{"simpleText":"@eva"},"headerSubtext":{"runs":[{"text":"Te damos la bienvenida"}]}}}}})"
            + R"(,{"addChatItemAction":{"item":{"liveChatPlaceholderItemRenderer":{"id":"hueco"}}}},{"removeChatItemAction":{"targetItemId":"m1"}},{"removeChatItemByAuthorAction":{"externalChannelId":"UCa"}})"
            + R"(,{"replaceChatItemAction":{"targetItemId":"hueco","replacementItem":{"liveChatTextMessageRenderer":{"id":"m5","timestampUsec":"203","message":{"runs":[{"text":"x"}]}}}}},{"desconocida":1},7)")};
        events = client.poll();
        CHECK(events && events->size() == 6 && sent.back().body.find("\"c1\"") != std::string::npos);
        if (events && events->size() == 6) {
            const auto& paid = (*events)[1].message;
            CHECK(!(*events)[0].message.old && paid.kind == chat::Kind::Paid && paid.amount == "5,00 €" && paid.moderator && paid.member && paid.badge == "b" && paid.headerColor == 4278239141u);
            CHECK((*events)[2].message.kind == chat::Kind::Member && (*events)[2].message.headline.size() == 1);
            CHECK((*events)[3].type == chat::Event::Type::Remove && (*events)[3].target == "m1" && (*events)[4].type == chat::Event::Type::RemoveAuthor && (*events)[5].type == chat::Event::Type::Replace);
        }
        // A dropout does not close the chat; on reconnect, already seen messages are not repeated as new.
        CHECK(client.poll() && !client.error().empty());
        replies = {{200, "{}"}};
        CHECK(!client.poll());
        replies = {{200, page}, live("c3", textMessage("m2", "200", R"({"text":"!bsr 25f"})") + "," + textMessage("m6", "300", R"({"text":"newer"})"))};
        events = client.open("abcdefghijk");
        CHECK(events && events->size() == 2 && (*events)[0].message.old && !(*events)[1].message.old);
        replies = {{200, R"({"actions":[{"updateViewershipAction":{"viewCount":{"videoViewCountRenderer":{"originalViewCount":"1234"}}}}]})"}, {200, "<html>none</html>"}};
        CHECK(client.viewers() == 1234 && !client.open("other") && client.error().find("private") != std::string::npos);
    }
    { // Requests.
        using namespace requests;
        CHECK(parseCommand("!bsr 25F") && parseCommand("!bsr 25F")->key == "25f" && parseCommand("  !SR https://beatsaver.com/maps/25f?x ")->key == "25f");
        CHECK(!parseCommand("hello !bsr 25f") && !parseCommand("!bsr") && !parseCommand("!bsr ../x") && !parseCommand("!bsr 123456789") && !parseCommand("") && !parseCommand("!"));
        CHECK(parseCommand("!oops")->type == Command::Type::Cancel && parseCommand("!close")->type == Command::Type::Close);
        const std::string hash(40, 'A');
        const auto song = parseSong(R"({"id":"25f","name":"n","metadata":{"songName":"Beat/Saber..","levelAuthorName":"Me: ñ","duration":100},"stats":{"score":0.95},"versions":[{"state":"Published","hash":")" + hash + R"(","coverURL":"https://c","downloadURL":"https://d","diffs":[{"nps":2.5},{"nps":4}]}]})");
        CHECK(song && song->seconds == 100 && song->nps == 4 && song->hash == lower(hash) && folderName(*song) == "25f (BeatSaber.. - Me)");
        CHECK(!parseSong("{}") && !parseSong(R"({"error":"Not Found"})") && !parseSong(R"({"id":"../x","versions":[{"hash":"a","downloadURL":"https://d"}]})"));
        RequestSettings limits;
        CHECK(rejection(*song, limits).empty());
        limits.maxMinutes = 1; CHECK(!rejection(*song, limits).empty()); limits.maxMinutes = 0;
        limits.maxNps = 3; CHECK(!rejection(*song, limits).empty()); limits.maxNps = 0;
        limits.minScore = 95; CHECK(rejection(*song, limits).empty());
        limits.perUser = 1; limits.maxQueue = 2;
        Queue queue;
        const auto add = [&](const char* key, const char* user) {
            if (!queue.check(key, user, limits).empty()) return false;
            Request request; request.song = *song; request.song.key = key; request.user = request.userId = user;
            queue.items.push_back(request);
            return true;
        };
        CHECK(add("1", "ana") && !add("1", "luis") && !add("2", "ana") && add("2", "luis") && !add("3", "eva"));
        queue.find("2")->saved = true; // Saved ones take no slot.
        CHECK(add("3", "luis") && queue.waiting() == 2);
        queue.find("3")->state = State::Downloading;
        CHECK(queue.cancel("luis").empty() && !queue.cancel("ana").empty() && queue.waiting() == 1);
        queue.blockUser("eva"); queue.blockedMaps.insert("9");
        CHECK(!add("4", "eva") && !add("9", "ana"));
        Queue restored;
        restored.parse(queue.serialize());
        CHECK(restored.items.size() == 2 && restored.find("2")->saved && restored.find("3")->state == State::Waiting && restored.blockedUsers.contains("eva") && restored.serialize().find("ñ") != std::string::npos);
        restored.parse("basura");
        CHECK(restored.items.size() == 2);
    }
    { // Reading aloud.
        chat::Message message;
        SpeechSettings settings;
        message.author = "@maria_luz-x3k";
        message.runs = {{"heeeeeeello look https://x.y/z ", {}}, {"face", "https://e"}};
        CHECK(speech::speakable(message, settings) == "maria luz says: heeello look a link");
        message.kind = chat::Kind::Paid; message.amount = "5 €"; message.runs.clear();
        CHECK(speech::speakable(message, settings) == "maria luz sends 5 €");
        message.kind = chat::Kind::Text; message.runs = {{"!bsr 25f", {}}};
        CHECK(speech::speakable(message, settings).empty());
        CHECK(speech::shorten(std::string(189, 'a') + "ññ") == std::string(189, 'a') && speech::shorten("ñ") == "ñ");
        message.runs = {{"hello", {}}}; settings.onlySpecial = true;
        CHECK(speech::speakable(message, settings).empty());
        settings.onlySpecial = false; message.old = true;
        CHECK(speech::speakable(message, settings).empty());
        speech::Sound tone{24000, std::vector<std::int16_t>(24000)};
        for (std::size_t i = 0; i < tone.samples.size(); ++i) tone.samples[i] = static_cast<std::int16_t>(8000 * std::sin(static_cast<double>(i) * 0.1));
        const auto crossings = [](const auto& samples) { int count = 0; for (std::size_t i = 1; i < samples.size(); ++i) count += (samples[i - 1] < 0) != (samples[i] < 0); return count; };
        for (const float speed : {0.7f, 1.5f}) { // Changes the duration, not the pitch.
            const auto result = speech::stretch(tone, speed);
            const double length = static_cast<double>(result.samples.size()) / 24000, expected = crossings(tone.samples) * length;
            CHECK(std::fabs(length * speed - 1) < 0.08 && std::fabs(crossings(result.samples) - expected) < expected * 0.03);
        }
        CHECK(speech::stretch({24000, {1, 2}}, 1.5f).samples.size() == 2);
        CHECK(speech::resample({22050, std::vector<std::int16_t>(2205, 1000)}, 48000, 1).size() == 4800);
    }
    { // Voice mixed with the game.
        CHECK(gameSample(1, 0.5f) == 16383 && gameSample(0.8f, 1.5f) == 32767 && gameSample(-1, 0) == 0);
        VoiceRing ring(100, 20);
        std::vector<float> voice(10, 0.5f);
        std::vector<std::int16_t> game(8, 30000);
        CHECK(ring.push(voice) == 10);
        ring.mix(game);
        CHECK(game[0] == 32767 && game[7] == 32767);
        std::vector<std::int16_t> quiet(20, 0);
        ring.mix(quiet); // Six samples were left: the rest, silence.
        CHECK(quiet[11] == 16383 && quiet[12] == 0);
        ring.push(std::vector<float>(90, 0.1f)); ring.push(std::vector<float>(50, 0.2f)); // Only ten more fit.
        ring.mix(quiet); // Delay has built up: skip to the recent part.
        std::vector<std::int16_t> late(20, 0);
        ring.mix(late);
        CHECK(late[0] == 6553 && late[19] == 6553 && std::vector<std::int16_t>(quiet.begin() + 18, quiet.end())[0] != 0);
        ring.push(voice); ring.clear();
        std::fill(late.begin(), late.end(), std::int16_t{0}); ring.mix(late);
        CHECK(late[0] == 0);
    }
    { // The game drops while you speak and comes back when you stop.
        const float block = 512.f / 48000;
        Ducker ducker;
        const auto run = [&](float level, float seconds) { for (float t = 0; t < seconds; t += block) ducker.update(level, block, 0.4f); return ducker.gain(); };
        const auto talk = [&](float level, float seconds) { for (float t = 0; t < seconds; t += 0.25f) { run(level, 0.18f); run(level / 10, 0.07f); } return ducker.gain(); };
        CHECK(run(0, 3) > 0.99f && run(0.3f, 0.02f) > 0.99f && run(0, 1) > 0.99f); // A knock does nothing.
        CHECK(talk(0.1f, 0.5f) < 0.45f);
        CHECK(run(0.002f, 0.4f) < 0.45f); // A pause between words.
        const float returning = run(0.002f, 0.6f);
        CHECK(returning > 0.45f && returning < 0.95f && run(0.002f, 2.5f) > 0.98f); // Gradual.
        CHECK(talk(0.1f, 60) < 0.45f); // A long speech does not turn into background.
        run(0.002f, 4);
        run(0.03f, 60); // Steady music leaking into the microphone does...
        CHECK(ducker.gain() > 0.98f && talk(0.25f, 0.5f) < 0.5f); // ...and the voice is still heard over it.
        Ducker mixer;
        std::vector<std::int16_t> game(1024, 10000), voice(1024, 0);
        mixer.mix(game, voice, block, 0.4f);
        CHECK(game[0] == 10000 && game[1023] == 10000); // In silence nothing changes.
        std::int16_t last = 10000;
        int jump = 0;
        for (int i = 0; i < 60; ++i) {
            std::fill(game.begin(), game.end(), std::int16_t{10000});
            for (std::size_t at = 0; at < voice.size(); ++at) voice[at] = at / 2 % 2 ? 6000 : -6000;
            mixer.mix(game, voice, block, 0.4f);
            for (std::size_t at = 0; at < game.size(); at += 2) { const auto alone = static_cast<std::int16_t>(game[at] - voice[at]); jump = std::max(jump, std::abs(alone - last)); last = alone; }
        }
        CHECK(std::abs(last - 4000) < 60 && jump < 10); // It reaches the chosen volume without steps.
        std::fill(game.begin(), game.end(), std::int16_t{10000});
        Ducker off;
        for (int i = 0; i < 60; ++i) off.update(0.3f, block, 1);
        CHECK(off.gain() == 1);
    }
    { // Quick panel: passing the controller in front does nothing.
        using namespace quick;
        FocusLock lock;
        const float dt = 1.f / 90;
        const auto run = [&](float seconds, bool pointing, Button over, bool trigger) { FocusLock::Result all; for (float t = 0; t < seconds; t += dt) { const auto step = lock.update(dt, 1, pointing, over, trigger); all.opened |= step.opened; all.closed |= step.closed; if (step.pressed != Button::None) all.pressed = step.pressed; } return all; };
        for (int i = 0; i < 20; ++i) { CHECK(!run(0.6f, true, Button::Microphone, true).opened); run(0.2f, false, Button::None, false); }
        run(0.6f, true, Button::None, false); run(0.05f, false, Button::None, false); // A tremor is forgiven.
        CHECK(run(0.45f, true, Button::Microphone, true).opened);
        CHECK(run(0.5f, true, Button::Microphone, true).pressed == Button::None); // The trigger was already held.
        run(0.1f, true, Button::Microphone, false);
        CHECK(run(0.3f, true, Button::Microphone, true).pressed == Button::Microphone);
        run(0.1f, true, Button::Stop, false);
        CHECK(run(1.f, true, Button::Stop, true).pressed == Button::None); // Ending requires holding it.
        run(0.1f, true, Button::Stop, false);
        CHECK(run(1.6f, true, Button::Stop, true).pressed == Button::Stop);
        CHECK(run(3, false, Button::None, false).closed && lock.state() == FocusLock::State::Locked);
        CHECK(!lock.update(30, 1, true, Button::None, false).opened); // A game stall does not count as aiming.
        CHECK(hit(20, 70) == Button::Microphone && hit(160, 240) == Button::Stop && hit(5, 5) == Button::None && hit(150, 70) == Button::None);
    }
    { // Request window: every button answers in its place and they do not overlap.
        using namespace board;
        CHECK((hit(360, 10) == Hit{Action::Close, -1}) && (hit(20, 60) == Hit{Action::Queue, -1}) && (hit(390, 60) == Hit{Action::Saved, -1}) && (hit(330, 380) == Hit{Action::Next, -1}));
        CHECK((hit(100, topOf(0) + 50) == Hit{Action::Main, 0}) && (hit(200, topOf(1) + 60) == Hit{Action::Keep, 1}) && (hit(345, topOf(2) + 60) == Hit{Action::Block, 2}) && hit(100, topOf(1) + 10) == Hit{});
        CHECK(topOf(rows) <= previous.y && previous.y + previous.height <= height);
        for (const float k : {0.6f, 1.4f, 2.f}) CHECK(openButton(k).x > 200 && openButton(k).x + openButton(k).width <= width);
    }
    { // Stabiliser: removes shake, follows turns and never leaves the eye image.
        const Fov fov{-0.933f, 1.f, -1.192f, 1.111f};
        constexpr float aspect = 16.f / 9, dt = 1.f / 30;
        const auto at = [](const Warp& m, float x, float y) { const float w = m[2] * x + m[5] * y + m[8]; return std::array{(m[0] * x + m[3] * y + m[6]) / w, (m[1] * x + m[4] * y + m[7]) / w}; };
        const auto inside = [&](const Warp& m) { for (const float x : {0.f, 1.f}) for (const float y : {0.f, 1.f}) { const auto p = at(m, x, y); if (p[0] < -1e-3f || p[0] > 1.001f || p[1] < -1e-3f || p[1] > 1.001f) return false; } return true; };
        // World direction seen at the centre of the output image.
        const auto looksAt = [&](const Warp& m, Rotation eye) { const auto p = at(m, 0.5f, 0.5f); return rotation::apply(eye, {fov.left + p[0] * (fov.right - fov.left), fov.down + p[1] * (fov.up - fov.down), -1}); };
        Stabilizer camera;
        const auto same = [](const Warp& a, const Warp& b) { for (std::size_t i = 0; i < 9; ++i) if (std::fabs(a[i] - b[i]) > 1e-5f) return false; return true; };
        CHECK(same(camera.update(fov, aspect, 120, 0, {0, true}, rotation::euler(0, 1, 0), dt), warpFor(cropFor(fov, aspect, 120)))); // Off: the usual crop.
        CHECK(same(camera.update(fov, aspect, 120, 0, {1, true}, {}, dt), warpFor(cropFor(fov, aspect, 120)))); // Without knowing the rotation, too.
        float least = 9, most = -9;
        for (int i = 0; i < 300; ++i) { // One-degree tremor at 3 Hz.
            const auto eye = rotation::euler(0, 0.0175f * std::sin(static_cast<float>(i) * dt * 18.85f), 0);
            const auto warp = camera.update(fov, aspect, 120, 0, {0.5f, true}, eye, dt);
            CHECK(inside(warp));
            const auto seen = looksAt(warp, eye);
            if (i > 60) { least = std::min(least, seen[0] / -seen[2]); most = std::max(most, seen[0] / -seen[2]); }
        }
        CHECK(most - least < 0.35f * 0.035f); // Less than a third remains.
        for (int i = 0; i < 400; ++i) { // Abrupt head movements on all axes.
            const float t = static_cast<float>(i) * dt;
            CHECK(inside(camera.update(fov, aspect, 120, -10, {1, true}, rotation::euler(0.6f * std::sin(t * 7), 1.5f * std::sin(t * 5), 0.4f * std::sin(t * 3)), dt)));
        }
        const auto still = rotation::euler(0.2f, 2.f, 0);
        Warp warp{};
        for (int i = 0; i < 90; ++i) warp = camera.update(fov, aspect, 60, 0, {1, false}, still, dt);
        const auto seen = looksAt(warp, still), wanted = rotation::apply(still, {0, 0, -1});
        const float size = std::sqrt(seen[0] * seen[0] + seen[1] * seen[1] + seen[2] * seen[2]);
        CHECK((seen[0] * wanted[0] + seen[1] * wanted[1] + seen[2] * wanted[2]) / size > 0.9999f); // When you stop, it looks where you do.
        CHECK(rotation::angle(rotation::level(rotation::euler(0.3f, 1, 0.05f), 0.09f), rotation::euler(0.3f, 1, 0)) < 0.002f);
        CHECK(rotation::angle(rotation::predict(rotation::euler(0, 0.1f, 0), rotation::euler(0, 0.12f, 0)), rotation::euler(0, 0.14f, 0)) < 0.002f);
        CHECK(rotation::angle(rotation::predict(rotation::euler(0, 0, 0), rotation::euler(0, 1, 0)), rotation::euler(0, 1, 0)) < 0.002f);
        CHECK(inside(camera.update({-0.933f, 1.f, 1.111f, -1.192f}, aspect, 120, 0, {0.5f, true}, still, dt))); // Upside-down image.
    }
    { // Following camera: reaches where you look without jerks, removes the shake and jumps if you are moved.
        constexpr float dt = 1.f / 72;
        Follower camera;
        const Pose start{{0, 1.7f, 0}, rotation::euler(0, 0, 0)}, turned{{0, 1.7f, 0}, rotation::euler(0, 1, 0)};
        CHECK(rotation::angle(camera.update(start, 0.35f, 0.1f, dt).turn, start.turn) < 0.002f);
        float before = 0, first = 0, largest = 0;
        for (int i = 0; i < 216; ++i) { // A sharp 57° turn: three seconds.
            const float angle = rotation::angle(camera.update(turned, 0.35f, 0.1f, dt).turn, start.turn), step = angle - before;
            if (i == 0) first = step;
            largest = std::max(largest, step);
            CHECK(step >= -1e-3f && angle <= 1.002f); // Neither goes back nor overshoots.
            before = angle;
        }
        CHECK(first < largest / 3 && before > 0.99f); // Starts slowly and gets there in the end.
        camera.reset();
        camera.update(start, 0.35f, 0.1f, dt);
        float least = 9, most = -9;
        for (int i = 0; i < 360; ++i) { // One degree of shake at 3 Hz.
            const auto seen = camera.update({start.position, rotation::euler(0, 0.0175f * std::sin(static_cast<float>(i) * dt * 18.85f), 0)}, 0.35f, 0.1f, dt);
            const auto way = rotation::apply(seen.turn, {0, 0, -1});
            if (i > 144) { least = std::min(least, way[0]); most = std::max(most, way[0]); }
        }
        CHECK(most - least < 0.035f / 8);
        CHECK(camera.update({{0.3f, 1.2f, 0}, turned.turn}, 0, 0, dt).position[1] == 1.2f); // Without delay it stays glued.
        CHECK(camera.update({{0.3f, 1.2f, 0}, turned.turn}, 0.35f, 1, dt).position[0] == 0.3f);
        CHECK(camera.update({{5, 1.7f, 0}, start.turn}, 1, 1, dt).position[0] == 5); // Moved elsewhere: no gliding.
        Settings upgraded;
        CHECK(storage::parse(R"({"version": 4, "cameraFov": 80, "cameraSmoothing": 0.5, "cameraInGame": false})", upgraded));
        CHECK(upgraded.camera.fov == 90 && upgraded.camera.smoothing == 1 && upgraded.camera.inGame);
        CHECK(storage::parse(R"({"version": 4, "cameraFov": 110, "cameraSmoothing": 0.2})", upgraded) && upgraded.camera.fov == 110 && upgraded.camera.smoothing == 0.2f);
        CHECK(storage::parse(R"({"version": 5, "cameraFov": 150})", upgraded) && upgraded.camera.fov == 150);
        CHECK(storage::parse(R"({"version": 5, "cameraSmoothing": 9, "cameraTilt": -12})", upgraded) && upgraded.camera.smoothing == 1 && upgraded.camera.tilt == -12);
    }
    { // A first-version configuration receives what is new without losing what had been changed.
        Settings old;
        CHECK(storage::parse(R"({"chatTextScale": 1, "chatMenuX": 0, "chatMenuY": 3.4, "chatMenuZ": 4.2, "chatMenuWidth": 2.2, "chatGameX": 1, "chatGameY": 3.7, "chatGameZ": 7.5, "chatGameWidth": 3.2, "speech": false, "speechInStream": false, "autoStart": true})", old));
        CHECK(old.version == Settings::current && old.chat.textScale == 1.4f && old.chat.menu.width == 2.6f && old.chat.game.x == 1 && old.chat.game.width == 3.2f && old.speech.enabled && old.speech.inStream && old.autoStart);
        old.speech.enabled = false;
        CHECK(storage::parse(storage::serialize(old), old) && !old.speech.enabled); // And only once.
        CHECK(storage::parse(R"({"version": 2, "description": "Live from Meta Quest. Started on {date} at {time}."})", old) && old.description == Settings{}.description);
        CHECK(storage::parse(R"({"version": 2, "description": "Mine"})", old) && old.description == "Mine");
        CHECK(storage::parse(R"({"version": 5, "speechLanguage": "es"})", old));
        CHECK(old.speech.language == "es" && old.voice.gain == 2.5f && old.voice.game == 1 && old.voice.duck);
        CHECK(storage::parse(R"({"version": 6, "microphoneGain": 3, "gameVolume": 0.25})", old) && old.voice.gain == 3 && old.voice.game == 0.25f);
        CHECK(storage::parse(R"({"version": 7, "microphoneGain": 1.5, "gameVolume": 9})", old) && old.voice.gain == 1.5f && old.voice.game == 1);
        Settings third; // From version 3: what is new comes in, the chat you had moved stays.
        CHECK(storage::parse(R"({"version": 3, "fov": 120, "stereo": "leftRight", "audioKbps": 160, "chatHideCommands": false, "chatHeight": 0.7, "chatMenuX": 1.32, "chatGameX": 0, "chatGameY": 4.2, "chatGameZ": 7.5, "chatGameWidth": 4.6})", third));
        CHECK(third.video.fov == 70 && third.audioKbps == 384 && third.chat.hideCommands && third.chat.height == 1.25f && third.chat.menu.x == 1.32f && third.chat.game.y == ChatSettings{}.game.y);
        CHECK(storage::parse(R"({"version": 4, "stereo": "off", "audioKbps": 128, "chatHideCommands": false})", third) && third.audioKbps == 128 && !third.chat.hideCommands);
    }
    CHECK(utf::widen("añ€😀") == u"añ€😀" && utf::narrow(u"añ€😀") == "añ€😀" && utf::widen("\xFF\xC3").size() == 2);
    { // Vector icons.
        const auto steps = svg::parse("M1 2l.5.5-1-1H4v-2c1 1 2 2 3 3s1 1 2 2zm1 1L0,0");
        CHECK(steps.size() == 10 && steps[1].x == 1.5f && steps[1].y == 2.5f && steps[2].x == 0.5f && steps[3].x == 4 && steps[4].y == -0.5f);
        CHECK(steps.size() == 10 && steps[5].type == 'C' && steps[5].x == 7 && steps[6].x1 == 8 && steps[7].type == 'Z' && steps[8].type == 'M' && steps[8].x == 2 && steps[8].y == 3);
        CHECK(svg::parse("M0 0A1 1 0 0 1 2 2").empty() && svg::parse("M0 0 ?").empty());
    }
    std::printf(failures ? "%d failures\n" : "All correct\n", failures);
    return failures ? 1 : 0;
}
