#pragma once
#include <cstdio>
#include <filesystem>
#include <memory>

class ExclusiveFile
{
public:
    // 读写打开；取得独占后才截断。返回的 FILE* 只在持有句柄期间借用。
    explicit ExclusiveFile(const std::filesystem::path &path);
    [[nodiscard]] std::FILE *get() const & noexcept { return file_.get(); }
    std::FILE *get() const && = delete;
    void renameTo(const std::filesystem::path &destination);

private:
    struct Close {
        void operator()(std::FILE *file) const noexcept { std::fclose(file); }
    };
    std::filesystem::path path_;
    std::unique_ptr<std::FILE, Close> file_;
};
