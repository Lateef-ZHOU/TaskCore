#pragma once
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <ostream>
#include <string>
#include <syncstream>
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

namespace detail {
// 同目录暂存，成功关闭后发布；中途失败由析构清理。
class StagedFile
{
public:
    StagedFile(const std::filesystem::path &path, std::ofstream &file) : path_(path), file_(file) {}
    StagedFile(const StagedFile &) = delete;
    StagedFile &operator=(const StagedFile &) = delete;
    ~StagedFile()
    {
        if (staging_.empty()) return;
        if (file_.is_open()) file_.close();
        std::error_code ignored;
        std::filesystem::remove(staging_ / "frame", ignored);
        std::filesystem::remove(staging_, ignored);
    }
    [[nodiscard]] bool open()
    {
        const auto dir = path_.parent_path();
        std::error_code ec;
        if (!dir.empty()) std::filesystem::create_directories(dir, ec);
        if (ec) {
            std::osyncstream(std::cerr) << "Cannot create acquisition directory: " << utf8Path(dir)
                << " for file: " << utf8Path(path_) << " (" << ec.message() << ')' << std::endl;
            return false;
        }
        if (std::filesystem::is_directory(path_, ec))
            return fail("open", std::make_error_code(std::errc::is_a_directory));

        // C++20 通过原子创建同卷目录独占暂存空间，并发写同一目标也各有自己的文件。
        static std::atomic<unsigned long long> serial{0};
        for (;;) {
            auto candidate = dir / (".acq-save-" + std::to_string(serial.fetch_add(1, std::memory_order_relaxed)));
            if (std::filesystem::create_directory(candidate, ec)) {
                staging_ = std::move(candidate);
                break;
            }
            if (ec && ec != std::errc::file_exists) return fail("open", ec);
        }
        file_.open(staging_ / "frame", std::ios::binary);
        if (!file_.is_open()) return fail("open", {errno, std::generic_category()});
        return true;
    }
    [[nodiscard]] bool commit()
    {
        file_.close();
        if (!file_) return fail("save", std::make_error_code(std::io_errc::stream));
        std::error_code ec;
        std::filesystem::rename(staging_ / "frame", path_, ec);
        if (ec) return fail("save", ec);
        return true;
    }
    bool fail(const char *stage, const std::error_code &ec) const
    {
        std::osyncstream(std::cerr) << "Cannot " << stage << " acquisition file: " << utf8Path(path_)
            << " (" << ec.message() << ')' << std::endl;
        return false;
    }
private:
    static std::string utf8Path(const std::filesystem::path &path)
    {
        const auto bytes = path.generic_u8string();
        return {bytes.begin(), bytes.end()};
    }
    const std::filesystem::path &path_;
    std::ofstream &file_;
    std::filesystem::path staging_;
};
} // namespace detail

// 每份文档拥有完整目标路径和写出链。成员按依赖顺序构造，Writer 只在同步遍历中借给节点。
template<std::size_t N>
class JsonDocument final : public JsonObject<N>
{
public:
    JsonDocument(const std::filesystem::path &directory, const std::filesystem::path &filename,
                 std::array<std::shared_ptr<JsonMember>, N> members)
        : JsonObject<N>(std::move(members)), path_(directory / filename),
          stream_(file_), writer_(stream_) {}

    JsonDocument(const JsonDocument &) = delete;
    JsonDocument &operator=(const JsonDocument &) = delete;
    JsonDocument(JsonDocument &&) = delete;
    JsonDocument &operator=(JsonDocument &&) = delete;

    [[nodiscard]] bool save()
    {
        detail::StagedFile staged(path_, file_);
        if (!staged.open()) return false;
        writer_.Reset(stream_);
        try {
            JsonObject<N>::write(writer_);
        } catch (const std::system_error &error) {
            return staged.fail("save", error.code());
        }
        return staged.commit();
    }

private:
    using JsonObject<N>::write;
    const std::filesystem::path path_;
    std::ofstream file_;
    rapidjson::OStreamWrapper stream_;
    Writer writer_;
};

} // namespace AcqJson
