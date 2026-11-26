#pragma once
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>

#include <rapidjson/ostreamwrapper.h>
#include <rapidjson/writer.h>

#include "ObjectPolicy.h"

namespace AcqJson {
using Writer = rapidjson::Writer<rapidjson::OStreamWrapper>;

[[nodiscard]] constexpr std::optional<rapidjson::SizeType> textLength(std::size_t size) noexcept
{
    if (!std::in_range<rapidjson::SizeType>(size)) return std::nullopt;
    return static_cast<rapidjson::SizeType>(size);
}

struct JsonValue
{
    virtual ~JsonValue() = default;
    [[nodiscard]] virtual bool write(Writer &out) const = 0;
};

struct JsonString : public JsonValue
{
    explicit JsonString(std::string text = {}) : value(std::move(text)) {}
    std::string value;
    [[nodiscard]] bool write(Writer &out) const override
    {
        const auto length = textLength(value.size());
        return length && out.String(value.data(), *length);
    }
};

struct JsonNull : public JsonValue
{
    [[nodiscard]] bool write(Writer &out) const override { return out.Null(); }
};

struct JsonBool : public JsonValue
{
    explicit JsonBool(bool flag = false) : value(flag) {}
    bool value;
    [[nodiscard]] bool write(Writer &out) const override { return out.Bool(value); }
};

template<int Precision>
struct JsonDouble : public JsonValue
{
    explicit JsonDouble(double number) : value(number) {}
    double value;
    [[nodiscard]] bool write(Writer &out) const override
    {
        if (!std::isfinite(value)) return out.Null();
        std::array<char, 32> buffer;
        const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
            value == 0.0 ? 0.0 : value, std::chars_format::general, Precision);
        return result.ec == std::errc{}
            && out.RawValue(buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data()), rapidjson::kNumberType);
    }
};

struct JsonInteger : public JsonValue
{
    explicit JsonInteger(std::int64_t number = 0) : value(number) {}
    std::int64_t value;
    [[nodiscard]] bool write(Writer &out) const override { return out.Int64(value); }
};

template<std::size_t N>
struct JsonArray : public JsonValue
{
    explicit JsonArray(std::array<std::shared_ptr<JsonValue>, N> elements = {})
        : elements_(std::move(elements)) {}

    [[nodiscard]] bool write(Writer &out) const override
    {
        if (!out.StartArray()) return false;
        for (const auto &element : elements_) {
            if (!(element ? element->write(out) : out.Null())) return false;
        }
        return out.EndArray();
    }

private:
    std::array<std::shared_ptr<JsonValue>, N> elements_;
};

class JsonMember final
{
    std::string key_;

public:
    JsonMember() = default;
    JsonMember(std::string key, std::shared_ptr<const JsonValue> node = {})
        : key_(std::move(key)), value(std::move(node)) {}

    std::shared_ptr<const JsonValue> value;

    [[nodiscard]] bool write(Writer &out) const
    {
        if (!value) return true;
        const auto length = textLength(key_.size());
        return length && out.Key(key_.data(), *length) && value->write(out);
    }
};

template<std::size_t N>
struct JsonObject : public JsonValue
{
    explicit JsonObject(std::array<JsonMember, N> &&members = {})
        : members_(std::move(members)) {}

    [[nodiscard]] bool write(Writer &out) const override
    {
        if (!out.StartObject()) return false;
        for (const auto &member : members_)
            if (!member.write(out)) return false;
        return out.EndObject();
    }

private:
    std::array<JsonMember, N> members_;
};

// 直接覆盖最终文件。写出中断时，该路径保留已经写入的内容。
template<std::size_t N>
class JsonDocument final : public JsonObject<N>
{
public:
    using JsonObject<N>::JsonObject;

    JsonDocument(const JsonDocument &) = delete;
    JsonDocument &operator=(const JsonDocument &) = delete;
    JsonDocument(JsonDocument &&) = delete;
    JsonDocument &operator=(JsonDocument &&) = delete;

    [[nodiscard]] bool save(const std::filesystem::path &path) const
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        {
            rapidjson::OStreamWrapper stream(file);
            Writer writer(stream);
            if (!JsonObject<N>::write(writer)) return false;
        }
        file.close();
        return static_cast<bool>(file);
    }

private:
    using JsonObject<N>::write;
};

static_assert(std::is_abstract_v<JsonValue>);
static_assert(ValueObject<JsonString>);
static_assert(ValueObject<JsonNull>);
static_assert(ValueObject<JsonBool>);
static_assert(ValueObject<JsonDouble<6>> && ValueObject<JsonDouble<17>>);
static_assert(ValueObject<JsonInteger>);
static_assert(ValueObject<JsonArray<0>> && ValueObject<JsonArray<1>>);
static_assert(ValueObject<JsonMember>);
static_assert(ValueObject<JsonObject<0>> && ValueObject<JsonObject<1>>);
static_assert(StationaryObject<JsonDocument<0>> && StationaryObject<JsonDocument<1>>);

} // namespace AcqJson
