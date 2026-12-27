#pragma once
// AMF0: the format of RTMP commands. Only what publishing needs.
#include "flv.hpp"
#include <bit>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace broadcast::amf {

using flv::Bytes;
using flv::View;

struct Value {
    enum class Type { Null, Number, Boolean, String, Object, Array };
    Type type = Type::Null;
    double number = 0;
    std::string text;
    std::vector<std::pair<std::string, Value>> fields; // In an Array, without a name.

    Value() = default;
    Value(double value) : type(Type::Number), number(value) {}
    Value(int value) : Value(static_cast<double>(value)) {}
    Value(bool value) : type(Type::Boolean), number(value) {}
    Value(std::string_view value) : type(Type::String), text(value) {}
    Value(const char* value) : Value(std::string_view(value)) {}
    static Value object(std::vector<std::pair<std::string, Value>> fields) { Value v; v.type = Type::Object; v.fields = std::move(fields); return v; }
    static Value array(std::initializer_list<Value> items) {
        Value v;
        v.type = Type::Array;
        for (const auto& item : items) v.fields.emplace_back("", item);
        return v;
    }
    const Value* find(std::string_view key) const {
        for (const auto& [name, value] : fields) if (name == key) return &value;
        return nullptr;
    }
    std::string_view string(std::string_view key) const { const auto* v = find(key); return v ? std::string_view(v->text) : std::string_view(); }
};

inline void writeText(Bytes& out, std::string_view text) {
    text = text.substr(0, 0xFFFF);
    flv::number(out, static_cast<std::uint32_t>(text.size()), 2);
    out.insert(out.end(), text.begin(), text.end());
}

inline void write(Bytes& out, const Value& value) {
    switch (value.type) {
        case Value::Type::Null: out.push_back(5); break;
        case Value::Type::Number: {
            const auto raw = std::bit_cast<std::uint64_t>(value.number);
            out.push_back(0);
            flv::number(out, static_cast<std::uint32_t>(raw >> 32), 4);
            flv::number(out, static_cast<std::uint32_t>(raw), 4);
            break;
        }
        case Value::Type::Boolean: out.insert(out.end(), {1, static_cast<std::uint8_t>(value.number != 0)}); break;
        case Value::Type::String: out.push_back(2); writeText(out, value.text); break;
        case Value::Type::Object:
            out.push_back(3);
            for (const auto& [name, field] : value.fields) { writeText(out, name); write(out, field); }
            out.insert(out.end(), {0, 0, 9});
            break;
        case Value::Type::Array:
            out.push_back(10);
            flv::number(out, static_cast<std::uint32_t>(value.fields.size()), 4);
            for (const auto& item : value.fields) write(out, item.second);
            break;
    }
}

// Reads values until the end or until the first data it does not understand. The data
// comes from the network: it never reads out of range and the depth is limited.
class Reader {
    View data_;
    bool valid_ = true;

    std::uint64_t number(std::size_t bytes) {
        if (data_.size() < bytes) { valid_ = false; data_ = {}; return 0; }
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < bytes; ++i) value = value << 8 | data_[i];
        data_ = data_.subspan(bytes);
        return value;
    }
    std::string text(std::size_t size) {
        if (data_.size() < size) { valid_ = false; data_ = {}; return {}; }
        std::string result(data_.begin(), data_.begin() + static_cast<std::ptrdiff_t>(size));
        data_ = data_.subspan(size);
        return result;
    }
    void readFields(Value& value, int depth) {
        while (valid_) {
            auto name = text(number(2));
            if (!data_.empty() && data_[0] == 9 && name.empty()) { number(1); return; }
            value.fields.emplace_back(std::move(name), read(depth + 1));
        }
    }

public:
    explicit Reader(View data) : data_(data) {}
    bool more() const { return valid_ && !data_.empty(); }
    Value read(int depth = 0) {
        if (depth > 8) valid_ = false;
        const auto marker = valid_ ? number(1) : 5;
        Value value;
        switch (marker) {
            case 0: return std::bit_cast<double>(number(8));
            case 1: return number(1) != 0;
            case 2: return std::string_view(text(number(2)));
            case 3: value.type = Value::Type::Object; readFields(value, depth); break;
            case 5: case 6: break;
            case 8: number(4); value.type = Value::Type::Object; readFields(value, depth); break;
            case 10:
                value.type = Value::Type::Array;
                for (auto count = number(4); count > 0 && valid_; --count) value.fields.emplace_back("", read(depth + 1));
                break;
            case 11: value = std::bit_cast<double>(number(8)); number(2); break;
            case 12: return std::string_view(text(number(4)));
            default: valid_ = false;
        }
        return value;
    }
};

}
