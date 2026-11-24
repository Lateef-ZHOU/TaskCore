#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ostream>
#include <string>
#include <system_error>
#include <utility>

#include <rapidjson/ostreamwrapper.h>
#include <rapidjson/writer.h>

namespace AcqJson {
using Writer = rapidjson::Writer<rapidjson::OStreamWrapper>;

template<class T>
concept JsonValue = requires(const T &value, Writer &out) {
    { value.write(out) } -> std::same_as<void>;
};

template<JsonValue Root>
struct JsonDocument
{
    Root root;
    void write(Writer &out) const { root.write(out); }
};

inline rapidjson::SizeType textLength(const std::string &text)
{
    if (!std::in_range<rapidjson::SizeType>(text.size()))
        throw std::system_error(std::make_error_code(std::errc::value_too_large));
    return static_cast<rapidjson::SizeType>(text.size());
}

// 枚举器同步提供成员或元素，子节点都在本次调用内写完。
template<class Members>
struct JsonObject
{
    Members members;
    void write(Writer &out) const
    {
        out.StartObject();
        members([&]<JsonValue V>(std::string key, const V &value) {
            JsonMember<V>{std::move(key), value}.write(out);
        });
        out.EndObject();
    }
private:
    template<JsonValue V>
    struct JsonMember
    {
        const std::string key;
        const V &value;
        void write(Writer &out) const
        {
            out.Key(key.data(), textLength(key));
            value.write(out);
        }
    };
};

template<class Elements>
struct JsonArray
{
    Elements elements;
    void write(Writer &out) const
    {
        out.StartArray();
        elements([&](const JsonValue auto &element) { element.write(out); });
        out.EndArray();
    }
};

struct JsonString
{
    std::string value;
    void write(Writer &out) const { out.String(value.data(), textLength(value)); }
};

struct JsonNull
{
    void write(Writer &out) const { out.Null(); }
};

struct JsonBool
{
    bool value;
    void write(Writer &out) const { out.Bool(value); }
};

struct JsonInteger
{
    std::int64_t value;
    void write(Writer &out) const { out.Int64(value); }
};

template<int Precision>
struct JsonNumber
{
    double value;
    void write(Writer &out) const
    {
        if (!std::isfinite(value)) {
            out.Null();
            return;
        }
        std::array<char, 32> buffer;
        const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
            value == 0.0 ? 0.0 : value, std::chars_format::general, Precision);
        if (result.ec != std::errc{}) throw std::system_error(std::make_error_code(result.ec));
        out.RawValue(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()), rapidjson::kNumberType);
    }
};
} // namespace AcqJson
