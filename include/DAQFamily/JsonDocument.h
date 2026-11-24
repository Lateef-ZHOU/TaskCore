#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

#include <rapidjson/ostreamwrapper.h>
#include <rapidjson/writer.h>

namespace AcqJson {
using Writer = rapidjson::Writer<rapidjson::OStreamWrapper>;

inline rapidjson::SizeType textLength(const std::string &text)
{
    if (!std::in_range<rapidjson::SizeType>(text.size()))
        throw std::system_error(std::make_error_code(std::errc::value_too_large));
    return static_cast<rapidjson::SizeType>(text.size());
}

struct JsonValue
{
    virtual ~JsonValue() = default;
    virtual void write(Writer &out) const = 0;
};

struct JsonString : public JsonValue
{
    explicit JsonString(std::string text = {}) : value(std::move(text)) {}
    std::string value;
    void write(Writer &out) const override { out.String(value.data(), textLength(value)); }
};

struct JsonNull : public JsonValue
{
    void write(Writer &out) const override { out.Null(); }
};

struct JsonBool : public JsonValue
{
    explicit JsonBool(bool flag = false) : value(flag) {}
    bool value;
    void write(Writer &out) const override { out.Bool(value); }
};

struct JsonInteger : public JsonValue
{
    explicit JsonInteger(std::int64_t number = 0) : value(number) {}
    std::int64_t value;
    void write(Writer &out) const override { out.Int64(value); }
};

template<int Precision>
struct JsonNumber : public JsonValue
{
    explicit JsonNumber(double number = 0.0) : value(number) {}
    double value;
    void write(Writer &out) const override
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

template<std::size_t N>
struct JsonArray : public JsonValue
{
    explicit JsonArray(std::array<std::shared_ptr<JsonValue>, N> elements = {})
        : elements_(std::move(elements)) {}

    void write(Writer &out) const override
    {
        out.StartArray();
        for (const auto &element : elements_) {
            if (element) element->write(out);
            else out.Null();
        }
        out.EndArray();
    }

private:
    std::array<std::shared_ptr<JsonValue>, N> elements_;
};

template<class Members>
struct JsonObject : public JsonValue
{
    explicit JsonObject(Members enumerate) : members(std::move(enumerate)) {}
    Members members;
    void write(Writer &out) const override;
};

// 对象成员按值持有键名和具体节点。
template<std::derived_from<JsonValue> Value>
    requires (!std::is_abstract_v<Value>)
struct JsonMember
{
    const std::string key;
    const Value value;

    void write(Writer &out) const
    {
        out.Key(key.data(), textLength(key));
        value.write(out);
    }
};

template<class Members>
void JsonObject<Members>::write(Writer &out) const
{
    out.StartObject();
    members([&]<class V>(std::string key, V &&value)
        requires std::derived_from<std::remove_cvref_t<V>, JsonValue>
              && std::constructible_from<std::remove_cvref_t<V>, V> {
        JsonMember{std::move(key), std::forward<V>(value)}.write(out);
    });
    out.EndObject();
}

template<std::derived_from<JsonValue> Root>
struct JsonDocument
{
    Root root;
    void write(Writer &out) const { root.write(out); }
};
} // namespace AcqJson
