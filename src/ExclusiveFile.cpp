#include "DAQFamily/ExclusiveFile.h"

#include <cerrno>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

ExclusiveFile::ExclusiveFile(const fs::path &path) : path_(fs::absolute(path))
{
    const auto openError = [&](std::error_code ec) { return fs::filesystem_error("open", path_, ec); };
#ifdef _WIN32
    const auto handle = CreateFileW(path_.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE,
                                    0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw openError({static_cast<int>(GetLastError()), std::system_category()});
    const int fd = _open_osfhandle(reinterpret_cast<std::intptr_t>(handle), _O_RDWR | _O_BINARY);
    if (fd == -1) {
        const int error = errno;
        CloseHandle(handle);
        throw openError({error, std::generic_category()});
    }
    file_.reset(_fdopen(fd, "r+b"));
    if (!file_) {
        const int error = errno;
        _close(fd);
        throw openError({error, std::generic_category()});
    }
#else
    const int fd = ::open(path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd == -1) throw openError({errno, std::generic_category()});
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0 && ::ftruncate(fd, 0) == 0)
        file_.reset(::fdopen(fd, "r+b"));
    if (!file_) {
        const int error = errno;
        ::close(fd);
        throw openError({error, std::generic_category()});
    }
#endif
}

void ExclusiveFile::renameTo(const fs::path &destination)
{
    if (!file_) throw std::system_error(std::make_error_code(std::errc::bad_file_descriptor));
    auto target = fs::absolute(destination).make_preferred();
#ifdef _WIN32
    const auto &name = target.native();
    if (name.size() > (std::numeric_limits<DWORD>::max() - sizeof(FILE_RENAME_INFO)) / sizeof(wchar_t))
        throw fs::filesystem_error("rename", path_, target, std::make_error_code(std::errc::filename_too_long));
    const auto bytes = name.size() * sizeof(wchar_t);
    const auto size = static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + bytes);
    auto storage = std::make_unique<std::byte[]>(size);
    auto *info = reinterpret_cast<FILE_RENAME_INFO *>(storage.get());
    info->ReplaceIfExists = TRUE;
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(info->FileName, name.data(), bytes);
    const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file_.get())));
    if (!SetFileInformationByHandle(handle, FileRenameInfo, info, size))
        throw fs::filesystem_error("rename", path_, target, {static_cast<int>(GetLastError()), std::system_category()});
#else
    // POSIX 按路径改名。调用方独占暂存目录，文件锁一直持有到发布结束。
    struct stat opened{}, named{};
    if (::fstat(::fileno(file_.get()), &opened) != 0 || ::lstat(path_.c_str(), &named) != 0)
        throw fs::filesystem_error("rename", path_, target, {errno, std::generic_category()});
    if (opened.st_dev != named.st_dev || opened.st_ino != named.st_ino)
        throw fs::filesystem_error("rename", path_, target, std::make_error_code(std::errc::invalid_argument));
    fs::rename(path_, target);
#endif
    path_.swap(target);
}
