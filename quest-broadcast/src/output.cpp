#include "output.hpp"
#include "log.hpp"
#include <chrono>

namespace broadcast {

bool FileOutput::open() {
    close();
    file_ = std::fopen((path_ + ".flv").c_str(), "wb");
    if (!file_) error_ = "Cannot write " + path_ + ".flv";
    return file_ != nullptr;
}
void FileOutput::begin(const StreamInfo& info) {
    const auto header = flv::fileHeader(info.audioKbps > 0);
    std::fwrite(header.data(), 1, header.size(), file_);
}
bool FileOutput::write(Packet::Kind kind, std::uint32_t ms, flv::View body) {
    const auto header = flv::fileTagHeader(kind == Packet::Kind::Video ? flv::Tag::Video : flv::Tag::Audio, ms, body.size());
    const auto end = flv::fileTagEnd(body.size());
    std::fwrite(header.data(), 1, header.size(), file_);
    std::fwrite(body.data(), 1, body.size(), file_);
    return std::fwrite(end.data(), 1, end.size(), file_) == end.size();
}
void FileOutput::close() {
    if (file_) std::fclose(file_);
    file_ = nullptr;
}

bool RtmpOutput::open() {
    close();
    error_.clear();
    const auto target = resolve_(error_);
    if (!target) return false;
    if (!socket_.connect(target->host, target->port, target->tls, error_)) return false;
    {
        std::lock_guard lock(mutex_);
        session_.emplace(*target);
        lost_ = false;
        flush();
    }
    reader_ = std::thread(&RtmpOutput::read, this);
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, std::chrono::seconds(10), [&] { return lost_ || session_->state() == rtmp::Session::State::Live || session_->state() == rtmp::Session::State::Failed; });
    if (session_->state() == rtmp::Session::State::Live) {
        codecs_ = session_->codecs();
        accepted_ = true;
        LOG_INFO("Connected to %s (HEVC %s, AV1 %s)", target->host.c_str(), codecs_.hevc ? "yes" : "no", codecs_.av1 ? "yes" : "no");
        return true;
    }
    error_ = !session_->error().empty() ? session_->error() : lost_ ? (accepted_ ? "The server closed the connection" : "The server closed the connection: check the key") : "The server does not answer";
    lock.unlock();
    close();
    return false;
}

void RtmpOutput::read() {
    std::vector<std::uint8_t> buffer(4096);
    while (true) {
        const int count = socket_.read(buffer);
        std::lock_guard lock(mutex_);
        if (count > 0) session_->receive({buffer.data(), static_cast<std::size_t>(count)});
        const bool failed = session_->state() == rtmp::Session::State::Failed;
        if (count <= 0 || failed || !flush()) lost_ = true;
        if (failed) error_ = session_->error();
        changed_.notify_all();
        if (lost_) return;
    }
}

bool RtmpOutput::flush() {
    const auto pending = session_->takeOutput();
    return pending.empty() || socket_.write(pending);
}

void RtmpOutput::begin(const StreamInfo& info) {
    std::lock_guard lock(mutex_);
    session_->metadata(info.video, info.codec, info.audioKbps, info.audioHz);
    flush();
}

bool RtmpOutput::write(Packet::Kind kind, std::uint32_t ms, flv::View body) {
    std::lock_guard lock(mutex_);
    if (lost_ || !session_) return false;
    if (kind == Packet::Kind::Video) session_->sendVideo(ms, body);
    else session_->sendAudio(ms, body);
    if (!flush()) { lost_ = true; if (error_.empty()) error_ = "The connection dropped"; }
    return !lost_;
}

void RtmpOutput::close() {
    {
        std::lock_guard lock(mutex_);
        if (session_ && !lost_) { session_->close(); flush(); }
        lost_ = true;
    }
    socket_.shutdown();
    if (reader_.joinable()) reader_.join();
    socket_.close();
    session_.reset();
}

}
