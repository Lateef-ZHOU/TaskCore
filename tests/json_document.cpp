#include "DAQFamily/JsonDocument.h"
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>

namespace fs = std::filesystem;
using namespace AcqJson;

namespace {
void check(bool ok, const char *message)
{
    if (!ok) throw std::runtime_error(message);
}

std::string readFile(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    check(input.is_open(), "cannot read published file");
    return {std::istreambuf_iterator<char>{input}, {}};
}

void checkLocked(const fs::path &path)
{
    try {
        ExclusiveFile competing(path);
    } catch (const fs::filesystem_error &error) {
#ifdef _WIN32
        check(error.code().category() == std::system_category() && error.code().value() == 32,
              "second open failed for a reason other than a sharing violation");
#else
        check(error.code() == std::errc::operation_would_block, "second open failed for a reason other than the lock");
#endif
        return;
    }
    throw std::runtime_error("second writer acquired the same file");
}

void run(const fs::path &directory)
{
    struct FailingValue final : JsonValue {
        void write(Writer &out) const override
        {
            out.StartArray();
            throw std::system_error(std::make_error_code(std::errc::io_error));
        }
    };
    const auto staging = directory / "tmp";
    fs::create_directory(staging);
    const fs::path name(u8"测量.json");
    const auto target = directory / name;
    { std::ofstream(target, std::ios::binary) << "previous"; }
    auto member = std::make_shared<JsonMember>("sample", std::make_unique<FailingValue>());
    JsonDocument<1> document{staging, "frame", {member}};
    try {
        (void)document.save();
        throw std::runtime_error("interrupted document returned a handle");
    } catch (const std::system_error &error) {
        check(error.code() == std::errc::io_error, "lost the write error");
    }
    check(fs::exists(staging / "frame") && readFile(target) == "previous", "document changed the publication path");
    member->value = std::make_unique<JsonInteger>(34);
    {
        // 销毁文档后句柄仍独占；跨目录改名后，仍以同一份额读回完整内容。
        auto saved = [&] {
            JsonDocument<1> transient{staging, "next", {member}};
            return transient.save();
        }();
        checkLocked(staging / "next");
        try {
            saved.renameTo(staging);
            throw std::runtime_error("published over a directory");
        } catch (const fs::filesystem_error &) {}
        check(fs::exists(staging / "next") && readFile(target) == "previous", "failed rename lost an existing file");
        saved.renameTo(target);
        check(!fs::exists(staging / "next"), "source name survived publication");
        checkLocked(target);
        check(std::fseek(saved.get(), 0, SEEK_SET) == 0, "cannot rewind transferred handle");
        std::array<char, 64> bytes{};
        const auto size = std::fread(bytes.data(), 1, bytes.size(), saved.get());
        check(std::string(bytes.data(), size) == R"({"sample":34})", "transferred handle has incomplete or truncated bytes");
    }
    check(readFile(target) == R"({"sample":34})", "renamed target differs");
    { auto retry = document.save(); }
    check(readFile(staging / "frame") == R"({"sample":34})", "failed document did not reset on retry");
}
}

int main()
{
    auto parent = fs::temp_directory_path();
    fs::path directory;
    for (unsigned int i = 0;; ++i) {
        directory = parent / ("family-json-handle-test-" + std::to_string(i));
        if (fs::create_directory(directory)) break;
    }
    try {
        run(directory);
        fs::remove_all(directory);
    } catch (const std::exception &error) {
        std::cerr << directory << " " << error.what() << '\n';
        return 1;
    }
}
