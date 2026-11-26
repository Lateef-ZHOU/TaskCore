#include "DAQFamily/JsonDocument.h"
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace fs = std::filesystem;
using namespace AcqJson;

namespace {
constexpr auto maxTextLength = std::numeric_limits<rapidjson::SizeType>::max();
static_assert(textLength(0) == 0 && textLength(maxTextLength) == maxTextLength);
static_assert(sizeof(std::size_t) <= sizeof(rapidjson::SizeType)
              || !textLength(static_cast<std::size_t>(maxTextLength) + 1));

void check(bool ok, const char *message)
{
    if (!ok) throw std::runtime_error(message);
}

std::string readFile(const fs::path &path)
{
    std::ifstream input(path, std::ios::binary);
    check(input.is_open(), "cannot read final file");
    return {std::istreambuf_iterator<char>{input}, {}};
}

void run(const fs::path &directory)
{
    struct FailingValue final : JsonValue {
        explicit FailingValue(const std::optional<int> &sample) : reading(sample) {}
        const std::optional<int> &reading;
        bool write(Writer &out) const override
        {
            return out.Int(reading.value_or(17)) && reading.has_value();
        }
    };
    const fs::path name(u8"测量.json");
    const auto target = directory / name;
    { std::ofstream(target, std::ios::binary) << "previous longer contents"; }
    std::optional<int> reading;
    auto samples = std::make_shared<const JsonArray<2>>(std::array<std::shared_ptr<JsonValue>, 2>{
        std::make_shared<FailingValue>(reading), std::make_shared<JsonInteger>(0)});
    const JsonDocument<2> document{{JsonMember{"sample", std::move(samples)},
                                    JsonMember{"after", std::make_shared<const JsonBool>(true)}}};
    check(!document.save(directory), "directory accepted as an output file");
    check(!document.save(directory / "missing" / name), "missing parent directory accepted");
    check(!document.save(target), "interrupted document reported success");
    const auto partial = directory / "partial.json";
    fs::rename(target, partial);
    check(readFile(partial) == R"({"sample":[17)", "interrupted save did not retain its prefix");
    reading = 34;
    check(document.save(target), "retry failed");
    const auto completed = directory / "completed.json";
    fs::rename(target, completed);
    check(readFile(completed) == R"({"sample":[34,0],"after":true})", "retry did not write a complete document");
    reading = 56;
    check(document.save(partial), "later save failed");
    check(readFile(partial) == R"({"sample":[56,0],"after":true})" && readFile(completed) == R"({"sample":[34,0],"after":true})",
          "later save did not use the new path");
#if defined(__linux__)
    if (fs::exists("/dev/full"))
        check(!document.save("/dev/full"), "failed file output reported success");
#endif
}
}

int main()
{
    auto parent = fs::temp_directory_path();
    fs::path directory;
    for (unsigned int i = 0;; ++i) {
        directory = parent / ("family-json-document-test-" + std::to_string(i));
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
