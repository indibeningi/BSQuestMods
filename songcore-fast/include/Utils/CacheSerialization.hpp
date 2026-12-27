#pragma once
#include "Utils/SelectiveCache.hpp"
#include <rapidjson/document.h>
#include <cmath>
#include <algorithm>

namespace SongCore::Utils {
inline rapidjson::Value SerializeCacheRecord(const SelectiveCacheRecord& data, rapidjson::Document::AllocatorType& allocator) {
    rapidjson::Value value(rapidjson::kObjectType);
    value.AddMember("directoryHash", data.directoryHash, allocator);
    auto string = [&](const char* key, const std::optional<std::string>& text) {
        if (text) value.AddMember(rapidjson::Value(key, allocator), rapidjson::Value(text->data(), text->size(), allocator), allocator);
    };
    string("sha1", data.sha1); string("identityFingerprint", data.identityFingerprint); string("durationFingerprint", data.durationFingerprint);
    string("catalogInfoFingerprint", data.catalogInfoFingerprint);
    if (data.songDuration && std::isfinite(*data.songDuration) && *data.songDuration >= 0) value.AddMember("songDuration", *data.songDuration, allocator);
    return value;
}
inline bool DeserializeCacheRecord(const rapidjson::Value& value, SelectiveCacheRecord& target) {
    if (!value.IsObject()) return false;
    auto hash = value.FindMember("directoryHash");
    if (hash == value.MemberEnd() || !hash->value.IsInt()) return false;
    SelectiveCacheRecord result;
    result.directoryHash = hash->value.GetInt();
    auto string = [&](const char* key, std::optional<std::string>& text) {
        auto entry = value.FindMember(key);
        if (entry != value.MemberEnd() && entry->value.IsString()) text = std::string(entry->value.GetString(), entry->value.GetStringLength());
    };
    string("sha1", result.sha1); string("identityFingerprint", result.identityFingerprint); string("durationFingerprint", result.durationFingerprint);
    string("catalogInfoFingerprint", result.catalogInfoFingerprint);
    if (result.sha1 && (result.sha1->size() != 40 || !std::all_of(result.sha1->begin(), result.sha1->end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }))) result.sha1.reset();
    auto duration = value.FindMember("songDuration");
    if (duration != value.MemberEnd() && duration->value.IsNumber()) {
        const float seconds = duration->value.GetFloat();
        if (std::isfinite(seconds) && seconds >= 0) result.songDuration = seconds;
    }
    target = std::move(result);
    return true;
}
}
