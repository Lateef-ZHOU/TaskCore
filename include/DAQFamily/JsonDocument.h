#pragma once
#include "DAQFamily/ExclusiveFile.h"
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

#include <rapidjson/filewritestream.h>
#include <rapidjson/writer.h>

namespace AcqJson {
using Writer = rapidjson::Writer<rapidjson::FileWriteStream>;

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

// 文档只写调用方指定的路径。成功时把仍然打开的独占句柄交给调用方。
template<std::size_t N>
class JsonDocument final : public JsonObject<N>
{
public:
    JsonDocument(const std::filesystem::path &directory, const std::filesystem::path &filename,
                 std::array<std::shared_ptr<JsonMember>, N> members)
        : JsonObject<N>(std::move(members)), path_(directory / filename) {}

    JsonDocument(const JsonDocument &) = delete;
    JsonDocument &operator=(const JsonDocument &) = delete;
    JsonDocument(JsonDocument &&) = delete;
    JsonDocument &operator=(JsonDocument &&) = delete;

    [[nodiscard]] ExclusiveFile save()
    {
        ExclusiveFile file(path_);
        std::array<char, 8192> buffer;
        rapidjson::FileWriteStream stream(file.get(), buffer.data(), buffer.size());
        writer_.emplace(stream);
        try {
            JsonObject<N>::write(*writer_);
        } catch (...) {
            writer_.reset();
            throw;
        }
        writer_.reset();
        stream.Flush();
        if (std::fflush(file.get()) != 0)
            throw std::system_error(errno, std::generic_category());
        if (std::ferror(file.get()))
            throw std::system_error(std::make_error_code(std::io_errc::stream));
        return file;
    }

private:
    using JsonObject<N>::write;
    const std::filesystem::path path_;
    std::optional<Writer> writer_;
};

} // namespace AcqJson
