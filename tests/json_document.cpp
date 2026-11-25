#include "DAQFamily/JsonDocument.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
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
    check(input.is_open(), "cannot read final file");
    return {std::istreambuf_iterator<char>{input}, {}};
}

void run(const fs::path &directory)
{
    struct FailingValue final : JsonValue {
        explicit FailingValue(const std::optional<int> &sample) : reading(sample) {}
        const std::optional<int> &reading;
        void write(Writer &out) const override
        {
            if (reading) {
                out.Int(*reading);
                return;
            }
            out.StartArray();
            out.Int(17);
            throw std::system_error(std::make_error_code(std::errc::io_error));
        }
    };
    const fs::path name(u8"测量.json");
    const auto target = directory / name;
    { std::ofstream(target, std::ios::binary) << "previous longer contents"; }
    std::optional<int> reading;
    const JsonDocument<1> document{{JsonMember{"sample", std::make_unique<FailingValue>(reading)}}};
    try {
        document.save(target);
        throw std::runtime_error("interrupted document reported success");
    } catch (const std::system_error &error) {
        check(error.code() == std::errc::io_error, "lost the write error");
    }
    const auto partial = directory / "partial.json";
    fs::rename(target, partial);
    check(readFile(partial) == R"({"sample":[17)", "interrupted save did not retain its prefix");
    reading = 34;
    document.save(target);
    const auto completed = directory / "completed.json";
    fs::rename(target, completed);
    check(readFile(completed) == R"({"sample":34})", "retry did not write a complete document");
    reading = 56;
    document.save(partial);
    check(readFile(partial) == R"({"sample":56})" && readFile(completed) == R"({"sample":34})",
          "later save did not use the new path");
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
