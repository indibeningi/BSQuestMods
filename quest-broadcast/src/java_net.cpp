#include "java_net.hpp"
#include "java_calls.hpp"
#include "log.hpp"
#include <algorithm>
#include <cstdio>
#include <filesystem>

namespace broadcast::java {

static JavaVM* machine = nullptr;

JNIEnv* environment() {
    // A native thread has to detach from the virtual machine before finishing.
    thread_local struct Attachment {
        JNIEnv* env = nullptr;
        bool attached = false;
        ~Attachment() { if (attached) machine->DetachCurrentThread(); }
    } attachment;
    if (!attachment.env && machine && machine->GetEnv(reinterpret_cast<void**>(&attachment.env), JNI_VERSION_1_6) != JNI_OK) {
        attachment.env = nullptr;
        attachment.attached = machine->AttachCurrentThread(&attachment.env, nullptr) == JNI_OK;
    }
    return attachment.env;
}

void setVm(JavaVM* vm) { machine = vm; }

bool Socket::connect(const std::string& host, int port, bool tls, std::string& error) {
    close();
    Calls java;
    auto socket = java.create("java/net/Socket", "()V");
    const auto address = java.create("java/net/InetSocketAddress", "(Ljava/lang/String;I)V", java.string(host), port);
    java.call(socket, "connect", "(Ljava/net/SocketAddress;I)V", address, 8000);
    java.call(socket, "setTcpNoDelay", "(Z)V", JNI_TRUE);
    java.call(socket, "setSendBufferSize", "(I)V", 262144); // With more, stalls would be noticed late.
    if (tls) {
        const auto factory = java.callStatic("javax/net/ssl/SSLSocketFactory", "getDefault", "()Ljavax/net/SocketFactory;");
        socket = java.call<jobject>(factory, "createSocket", "(Ljava/net/Socket;Ljava/lang/String;IZ)Ljava/net/Socket;", socket, java.string(host), port, JNI_TRUE);
        // Without this a valid certificate of any other site would be accepted.
        const auto parameters = java.call<jobject>(socket, "getSSLParameters", "()Ljavax/net/ssl/SSLParameters;");
        java.call(parameters, "setEndpointIdentificationAlgorithm", "(Ljava/lang/String;)V", java.string("HTTPS"));
        java.call(socket, "setSSLParameters", "(Ljavax/net/ssl/SSLParameters;)V", parameters);
        java.call(socket, "setSoTimeout", "(I)V", 8000);
        java.call(socket, "startHandshake", "()V");
        java.call(socket, "setSoTimeout", "(I)V", 0);
    }
    const auto input = java.call<jobject>(socket, "getInputStream", "()Ljava/io/InputStream;");
    const auto output = java.call<jobject>(socket, "getOutputStream", "()Ljava/io/OutputStream;");
    if (!java.ok()) { error = "Could not connect to " + host + " (" + java.error() + ")"; return false; }
    std::lock_guard lock(mutex_);
    socket_ = java->NewGlobalRef(socket);
    input_ = java->NewGlobalRef(input);
    output_ = java->NewGlobalRef(output);
    return true;
}

bool Socket::write(std::span<const std::uint8_t> data) {
    Calls java;
    const auto array = java.bytes(data);
    java.call(output_, "write", "([B)V", array);
    return java.ok();
}

int Socket::read(std::span<std::uint8_t> buffer) {
    Calls java;
    if (!java.ok()) return -1;
    const auto array = java->NewByteArray(static_cast<jsize>(buffer.size()));
    const auto count = java.call<jint>(input_, "read", "([B)I", array);
    if (!java.ok() || count <= 0) return -1;
    java->GetByteArrayRegion(array, 0, count, reinterpret_cast<jbyte*>(buffer.data()));
    return count;
}

void Socket::shutdown() {
    std::lock_guard lock(mutex_);
    if (!socket_) return;
    Calls java;
    java.call(socket_, "close", "()V");
}

void Socket::close() {
    shutdown();
    std::lock_guard lock(mutex_);
    if (!socket_) return;
    Calls java;
    for (auto* reference : {&socket_, &input_, &output_}) { java->DeleteGlobalRef(*reference); *reference = nullptr; }
}

youtube::Response http(const youtube::Request& request) {
    Calls java;
    const auto url = java.create("java/net/URL", "(Ljava/lang/String;)V", java.string(request.url));
    const auto connection = java.call<jobject>(url, "openConnection", "()Ljava/net/URLConnection;");
    java.call(connection, "setRequestMethod", "(Ljava/lang/String;)V", java.string(request.method));
    java.call(connection, "setConnectTimeout", "(I)V", 8000);
    java.call(connection, "setReadTimeout", "(I)V", 15000);
    const auto header = [&](const char* name, const std::string& value) {
        java.call(connection, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", java.string(name), java.string(value));
    };
    if (!request.agent.empty()) header("User-Agent", request.agent);
    if (!request.contentType.empty()) header("Content-Type", request.contentType);
    if (!request.token.empty()) header("Authorization", "Bearer " + request.token);
    if (request.method != "GET") {
        const auto size = static_cast<jint>(request.body.size());
        java.call(connection, "setDoOutput", "(Z)V", JNI_TRUE);
        java.call(connection, "setFixedLengthStreamingMode", "(I)V", size);
        const auto output = java.call<jobject>(connection, "getOutputStream", "()Ljava/io/OutputStream;");
        java.call(output, "write", "([B)V", java.bytes({reinterpret_cast<const std::uint8_t*>(request.body.data()), request.body.size()}));
        java.call(output, "close", "()V");
    }
    youtube::Response response;
    response.status = java.call<jint>(connection, "getResponseCode", "()I");
    if (!java.ok()) { LOG_ERROR("HTTP: %s", java.error().c_str()); return {}; }
    const auto input = java.call<jobject>(connection, response.status < 400 ? "getInputStream" : "getErrorStream", "()Ljava/io/InputStream;");
    if (input) {
        const auto array = java->NewByteArray(16384);
        while (response.body.size() < 4 << 20) {
            const auto count = java.call<jint>(input, "read", "([B)I", array);
            if (!java.ok() || count <= 0) break;
            const auto old = response.body.size();
            response.body.resize(old + static_cast<std::size_t>(count));
            java->GetByteArrayRegion(array, 0, count, reinterpret_cast<jbyte*>(response.body.data() + old));
        }
        java.call(input, "close", "()V");
    }
    return response;
}

bool download(const std::string& address, const std::string& path, std::int64_t limit, const std::function<bool(float)>& progress, std::string& error) {
    Calls java;
    const auto url = java.create("java/net/URL", "(Ljava/lang/String;)V", java.string(address));
    const auto connection = java.call<jobject>(url, "openConnection", "()Ljava/net/URLConnection;");
    java.call(connection, "setConnectTimeout", "(I)V", 8000);
    java.call(connection, "setReadTimeout", "(I)V", 20000);
    java.call(connection, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V", java.string("User-Agent"), java.string("QuestBroadcast"));
    const auto status = java.call<jint>(connection, "getResponseCode", "()I");
    if (!java.ok() || status != 200) { error = java.ok() ? "BeatSaver answered " + std::to_string(status) : "No connection"; return false; }
    const auto total = java.call<jint>(connection, "getContentLength", "()I");
    const auto input = java.call<jobject>(connection, "getInputStream", "()Ljava/io/InputStream;");
    if (!java.ok()) { error = "No connection"; return false; }
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) { error = "Cannot write to the headset"; return false; }
    const auto array = java->NewByteArray(65536);
    std::vector<jbyte> block(65536);
    std::int64_t received = 0;
    bool written = true, wanted = true;
    while (written && wanted && received <= limit) {
        const auto count = java.call<jint>(input, "read", "([B)I", array);
        if (!java.ok() || count <= 0) break;
        java->GetByteArrayRegion(array, 0, count, block.data());
        written = std::fwrite(block.data(), 1, static_cast<std::size_t>(count), file) == static_cast<std::size_t>(count);
        received += count;
        wanted = progress(total > 0 ? static_cast<float>(received) / static_cast<float>(total) : 0);
    }
    written = std::fclose(file) == 0 && written;
    error = !written ? "No space left on the headset" : !wanted ? "Cancelled" : received > limit ? "It is too large" : !java.ok() || (total > 0 && received != total) ? "The download was interrupted" : "";
    return error.empty();
}

bool unzip(const std::string& path, const std::string& folder, std::string& error) {
    Calls java;
    const auto file = java.create("java/io/FileInputStream", "(Ljava/lang/String;)V", java.string(path));
    const auto zip = java.create("java/util/zip/ZipInputStream", "(Ljava/io/InputStream;)V", file);
    const auto array = java.ok() ? java->NewByteArray(65536) : nullptr;
    std::vector<jbyte> block(65536);
    std::int64_t total = 0;
    int files = 0;
    error.clear();
    while (java.ok() && error.empty()) {
        const auto entry = java.call<jobject>(zip, "getNextEntry", "()Ljava/util/zip/ZipEntry;");
        if (!entry) break;
        const auto named = static_cast<jstring>(java.call<jobject>(entry, "getName", "()Ljava/lang/String;"));
        const auto name = java.text(named);
        java->DeleteLocalRef(named);
        java->DeleteLocalRef(entry);
        // A map is a flat folder. With a path inside the name it could write somewhere else.
        if (name.empty() || name.back() == '/' || name.find_first_of("/\\:") != std::string::npos || name.starts_with(".")) continue;
        if (++files > 400) { error = "The map has too many files"; break; }
        std::FILE* output = std::fopen((folder + "/" + name).c_str(), "wb");
        if (!output) { error = "Cannot write to the headset"; break; }
        while (true) {
            const auto count = java.call<jint>(zip, "read", "([B)I", array);
            if (!java.ok() || count <= 0) break;
            java->GetByteArrayRegion(array, 0, count, block.data());
            if ((total += count) > 1LL << 30) { error = "It is too large"; break; }
            if (std::fwrite(block.data(), 1, static_cast<std::size_t>(count), output) != static_cast<std::size_t>(count)) { error = "No space left on the headset"; break; }
        }
        if (std::fclose(output) != 0 && error.empty()) error = "No space left on the headset";
    }
    if (!java.ok()) error = "The map archive is damaged";
    Calls closing; // The other one no longer does anything if it failed.
    if (zip) closing.call(zip, "close", "()V");
    return error.empty();
}

}
