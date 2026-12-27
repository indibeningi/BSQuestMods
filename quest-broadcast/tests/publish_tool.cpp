// Publishes a raw video file to a local RTMP server, and saves it as
// FLV, using the same code as the mod. rtmp_tests.py runs it; it is not part of the mod.
// Every frame in the file starts with a delimiter (AUD in H.264/HEVC, TD in AV1).
#include "rtmp.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#define closesocket close
#endif

using namespace broadcast;
using flv::Bytes;
using flv::View;

static std::vector<View> accessUnits(Codec codec, View data) {
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i + 4 < data.size();) {
        if (codec == Codec::Av1) { // The OBUs must be walked: their data may look like a delimiter.
            if ((data[i] >> 3 & 15) == 2) starts.push_back(i);
            std::size_t size = 0, position = i + 1;
            for (int shift = 0; position < data.size(); shift += 7) {
                const auto byte = data[position++];
                size |= static_cast<std::size_t>(byte & 0x7F) << shift;
                if (!(byte & 0x80)) break;
            }
            i = position + size;
        } else {
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && flv::classify(codec, data.subspan(i + 3)) == flv::Nal::Delimiter) starts.push_back(i);
            ++i;
        }
    }
    std::vector<View> units;
    for (std::size_t i = 0; i < starts.size(); ++i)
        units.push_back(data.subspan(starts[i], (i + 1 < starts.size() ? starts[i + 1] : data.size()) - starts[i]));
    return units;
}

int main(int argc, char** argv) {
    if (argc != 5) return std::puts("usage: publish_tool <h264|hevc|av1> <input> <output.flv> <port>"), 2;
    const Codec codec = !std::strcmp(argv[1], "av1") ? Codec::Av1 : !std::strcmp(argv[1], "hevc") ? Codec::Hevc : Codec::H264;
    std::ifstream file(argv[2], std::ios::binary);
    const Bytes data{std::istreambuf_iterator<char>(file), {}};
    const auto units = accessUnits(codec, data);
    if (units.empty()) return std::puts("no frames"), 1;
    Bytes config(units[0].begin(), units[0].end());
    if (codec == Codec::Av1) { // Android delivers av1C: 4 bytes and the sequence header.
        const auto size = static_cast<std::size_t>(units[0][3]) + 2;
        config = {0x81, 0x05, 0x0C, 0};
        flv::append(config, units[0].subspan(2, size));
    }
    const auto header = flv::videoHeader(codec, config);
    if (header.empty()) return std::puts("invalid header"), 1;

    std::ofstream output(argv[3], std::ios::binary);
    const auto store = [&](const Bytes& bytes) { output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())); };
    const auto tag = [&](std::uint32_t ms, const Bytes& body) { store(flv::fileTagHeader(flv::Tag::Video, ms, body.size())); store(body); store(flv::fileTagEnd(body.size())); };
    store(flv::fileHeader(false));
    tag(0, header);

#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    addrinfo hints{}, *address = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    getaddrinfo("127.0.0.1", argv[4], &hints, &address);
    auto connection = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    bool open = false;
    for (int i = 0; i < 100 && !(open = connect(connection, address->ai_addr, static_cast<int>(address->ai_addrlen)) == 0); ++i) {
        closesocket(connection);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        connection = socket(address->ai_family, address->ai_socktype, address->ai_protocol);
    }
    if (!open) return std::puts("no connection"), 1;

    rtmp::Session session(*rtmp::parseTarget("rtmp://127.0.0.1:" + std::string(argv[4]) + "/live", "streamkey"));
    const auto flush = [&] {
        const auto pending = session.takeOutput();
        for (std::size_t sent = 0; sent < pending.size();) {
            const auto count = send(connection, reinterpret_cast<const char*>(pending.data()) + sent, static_cast<int>(pending.size() - sent), 0);
            if (count <= 0) return false;
            sent += static_cast<std::size_t>(count);
        }
        return true;
    };
    while (session.state() != rtmp::Session::State::Live) {
        std::uint8_t buffer[4096];
        if (!flush()) return std::puts("sending cut"), 1;
        const auto count = recv(connection, reinterpret_cast<char*>(buffer), sizeof buffer, 0);
        if (count <= 0) return std::puts("the server has closed"), 1;
        session.receive({buffer, static_cast<std::size_t>(count)});
        if (session.state() == rtmp::Session::State::Failed) return std::puts(session.error().c_str()), 1;
    }
    VideoSettings settings;
    settings.sanitize();
    session.metadata(settings, codec, 0, 0);
    session.sendVideo(0, header);
    for (std::size_t i = 0; i < units.size(); ++i) {
        const auto frame = flv::videoFrame(codec, units[i], i == 0);
        const auto ms = static_cast<std::uint32_t>(i * 1000 / 30);
        tag(ms, frame.body);
        session.sendVideo(ms, frame.body);
    }
    session.close();
    if (!flush()) return std::puts("sending cut"), 1;
#ifdef _WIN32
    shutdown(connection, SD_SEND);
#else
    shutdown(connection, SHUT_WR);
#endif
    std::uint8_t rest[4096];
    while (recv(connection, reinterpret_cast<char*>(rest), sizeof rest, 0) > 0) {}
    closesocket(connection);
    std::printf("%zu\n", units.size());
}
