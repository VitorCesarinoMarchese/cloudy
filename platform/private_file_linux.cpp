#include "platform/private_file.hpp"
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
namespace cloudy {
namespace {
[[noreturn]] void fail(const char *operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}
struct File {
    int fd;
    ~File() {
        if (fd >= 0)
            close(fd);
    }
};
} // namespace
bool read_private_file(const std::string &path, std::span<std::byte> contents) {
    const File file{open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (file.fd < 0)
        fail("open private file");
    struct stat info{};
    if (fstat(file.fd, &info) < 0)
        fail("stat private file");
    if (!S_ISREG(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 077) ||
        info.st_size != static_cast<off_t>(contents.size()))
        return false;
    while (!contents.empty()) {
        const auto count = read(file.fd, contents.data(), contents.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            fail("read private file");
        if (!count)
            throw std::runtime_error("short private file read");
        contents = contents.subspan(static_cast<std::size_t>(count));
    }
    return true;
}
void create_private_file(const std::string &path, std::span<const std::byte> contents) {
    const File file{open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)};
    if (file.fd < 0)
        fail("create private file");
    while (!contents.empty()) {
        const auto count = write(file.fd, contents.data(), contents.size());
        if (count < 0 && errno == EINTR)
            continue;
        if (count < 0)
            fail("write private file");
        if (!count)
            throw std::runtime_error("short private file write");
        contents = contents.subspan(static_cast<std::size_t>(count));
    }
}
} // namespace cloudy
