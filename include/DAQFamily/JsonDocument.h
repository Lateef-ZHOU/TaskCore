#pragma once
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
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

struct JsonMember
{
    const std::string key;
    std::unique_ptr<JsonValue> value;

    void write(Writer &out) const
    {
        out.Key(key.data(), textLength(key));
        if (value) value->write(out);
        else out.Null();
    }
};

template<std::size_t N>
struct JsonObject : public JsonValue
{
    explicit JsonObject(std::array<std::shared_ptr<JsonMember>, N> members = {})
        : members_(std::move(members)) {}

    void write(Writer &out) const override
    {
        out.StartObject();
        for (const auto &member : members_) {
            if (member) member->write(out);
        }
        out.EndObject();
    }

private:
    std::array<std::shared_ptr<JsonMember>, N> members_;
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

    // 调用方提供尚未打开的文件流。本次写出结束时关闭它，文档不保留借用。
    void save(const std::filesystem::path &path, std::ofstream &file)
    {
        if (file.is_open())
            throw std::filesystem::filesystem_error("open", path, std::make_error_code(std::errc::device_or_resource_busy));
        errno = 0;
        file.open(path, std::ios::binary | std::ios::trunc);
        if (!file) {
            std::error_code ec{errno, std::generic_category()};
            std::error_code ignored;
            if (std::filesystem::is_directory(path, ignored)) ec = std::make_error_code(std::errc::is_a_directory);
            else if (!ec) ec = std::make_error_code(std::io_errc::stream);
            throw std::filesystem::filesystem_error("open", path, ec);
        }
        rapidjson::OStreamWrapper stream(file);
        try {
            JsonObject<N>::write(writer_.emplace(stream));
        } catch (...) {
            writer_.reset();
            file.close();
            throw;
        }
        writer_.reset();
        file.close();
        if (!file) throw std::ios_base::failure("write");
    }

private:
    using JsonObject<N>::write;
    std::optional<Writer> writer_;
};

} // namespace AcqJson
