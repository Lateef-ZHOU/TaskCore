#include "DAQFamily/JsonDocument.h"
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
    check(input.is_open(), "cannot read final file");
    return {std::istreambuf_iterator<char>{input}, {}};
}

void run(const fs::path &directory)
{
    struct FailingValue final : JsonValue {
        void write(Writer &out) const override
        {
            out.StartArray();
            out.Int(17);
            throw std::system_error(std::make_error_code(std::errc::io_error));
        }
    };
    const fs::path name(u8"测量.json");
    const auto target = directory / name;
    { std::ofstream(target, std::ios::binary) << "previous longer contents"; }
    auto member = std::make_shared<JsonMember>("sample", std::make_unique<FailingValue>());
    JsonDocument<1> document{directory, name, {member}};
    try {
        document.save();
        throw std::runtime_error("interrupted document reported success");
    } catch (const std::system_error &error) {
        check(error.code() == std::errc::io_error, "lost the write error");
    }
    check(readFile(target) == R"({"sample":[17)", "interrupted save did not leave its prefix in the final file");
    member->value = std::make_unique<JsonInteger>(34);
    document.save();
    check(readFile(target) == R"({"sample":34})", "retry did not write a complete document");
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
