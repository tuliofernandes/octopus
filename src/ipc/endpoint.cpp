#include "endpoint.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace octopus::ipc {
namespace {

struct Directory {
    Fd fd;
    bool absent = false;
};

bool trustedAncestor(const struct stat &status) {
    if (status.st_uid != 0 && status.st_uid != geteuid())
        return false;
    return !(status.st_mode & (S_IWGRP | S_IWOTH)) || (status.st_mode & S_ISVTX);
}

bool localFilesystem(int fd) {
    struct statfs status{};
    if (fstatfs(fd, &status) < 0)
        return false;
    switch (static_cast<std::uint32_t>(status.f_type)) {
    case 0x9123683e: /* btrfs */
    case 0xef53:     /* ext2/3/4 */
    case 0xf2f52010: /* f2fs */
    case 0x794c7630: /* overlayfs */
    case 0x858458f6: /* ramfs */
    case 0x01021994: /* tmpfs */
    case 0x58465342: /* XFS */
    case 0x2fc12fc1: /* ZFS */
        return true;
    default:
        return false;
    }
}

Directory walk(const std::string &path, bool fallback, bool create) {
    Fd current(open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
    if (!current)
        return {};
    for (std::size_t start = 1; start < path.size();) {
        const auto end = path.find('/', start);
        const bool final = end == std::string::npos;
        const auto component = path.substr(start, final ? end : end - start);
        if (component.empty() || component == "." || component == "..")
            return {};
        Fd next(openat(current.get(), component.c_str(),
                       O_NOFOLLOW | O_PATH | O_DIRECTORY | O_CLOEXEC));
        if (!next && errno == ENOENT && fallback && final) {
            if (!localFilesystem(current.get()))
                return {};
            if (!create)
                return {{}, true};
            if (mkdirat(current.get(), component.c_str(), 0700) < 0 && errno != EEXIST)
                return {};
            next = Fd(openat(current.get(), component.c_str(),
                             O_NOFOLLOW | O_PATH | O_DIRECTORY | O_CLOEXEC));
        }
        struct stat status{};
        if (!next || fstat(next.get(), &status) < 0 || !S_ISDIR(status.st_mode))
            return {};
        if (final) {
            if (status.st_uid != geteuid() || (status.st_mode & 07777) != 0700 ||
                !localFilesystem(next.get()) ||
                faccessat(next.get(), ".", R_OK | W_OK | X_OK, AT_EACCESS) < 0)
                return {};
            return {std::move(next), false};
        }
        if (!trustedAncestor(status))
            return {};
        current = std::move(next);
        start = end + 1;
    }
    return {};
}

std::string env(const char *key) {
    const char *value = getenv(key);
    return value ? value : "";
}

std::string homeDirectory() {
    auto home = env("HOME");
    if (!home.empty())
        return home;
    for (std::size_t size = 4096; size <= 1024 * 1024; size *= 2) {
        std::vector<char> buffer(size);
        passwd information{};
        passwd *found = nullptr;
        const int result = getpwuid_r(geteuid(), &information, buffer.data(), size, &found);
        if (!result)
            return found && found->pw_dir ? found->pw_dir : "";
        if (result != ERANGE)
            break;
    }
    return {};
}

std::string normalizedDirectory(std::string path) {
    while (path.size() > 1 && path.back() == '/')
        path.pop_back();
    if (path.size() < 2 || path.front() != '/' ||
        path.size() + sizeof(socket_name) >= sizeof(sockaddr_un::sun_path))
        return {};
    return path;
}

} /* namespace */

Fd::Fd(int fd) : fd_(fd) {
    if (fd_ >= 0 && fd_ <= STDERR_FILENO) {
        fd_ = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        const auto error = errno;
        close(fd);
        errno = error;
    }
}

Fd::~Fd() {
    if (*this)
        close(fd_);
}

Fd::Fd(Fd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

Fd &Fd::operator=(Fd &&other) noexcept {
    if (this != &other) {
        Fd previous(std::move(*this));
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

Address Endpoint::address() const {
    Address result;
    result.value.sun_family = AF_UNIX;
    /**
     * Each process already opened and checked the runtime directory. Resolve
     * the socket name relative to that descriptor so a rename of an ancestor
     * cannot redirect bind() or connect() to another directory.
     */
    const auto pinned = "/proc/self/fd/" + std::to_string(directory.get()) + '/' + socket_name;
    std::memcpy(result.value.sun_path, pinned.c_str(), pinned.size() + 1);
    result.size = offsetof(sockaddr_un, sun_path) + pinned.size() + 1;
    return result;
}

Endpoint resolveEndpoint(bool create_fallback) {
    const auto runtime = normalizedDirectory(env("XDG_RUNTIME_DIR"));
    if (!runtime.empty()) {
        auto directory = walk(runtime, false, false);
        if (directory.fd)
            return {runtime + '/' + socket_name, false, std::move(directory.fd)};
    }
    auto home = homeDirectory();
    if (!home.empty()) {
        const auto fallback =
            normalizedDirectory(home + (home.back() == '/' ? "" : "/") + ".octopus");
        if (!fallback.empty()) {
            auto directory = walk(fallback, true, create_fallback);
            if (directory.fd || directory.absent)
                return {fallback + '/' + socket_name, true, std::move(directory.fd)};
        }
    }
    throw Error(ErrorCode::system, "no safe private Octopus runtime directory");
}

Fd localSocket() {
    Fd socket_fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0));
    if (!socket_fd)
        throw Error(ErrorCode::system, "unable to open IPC socket");
    return socket_fd;
}

bool sameUser(int fd) noexcept {
    ucred peer{};
    socklen_t size = sizeof(peer);
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && size == sizeof(peer) &&
           peer.uid == geteuid();
}

bool privateSocket(const struct stat &status) noexcept {
    return S_ISSOCK(status.st_mode) && status.st_uid == geteuid() &&
           (status.st_mode & 07777) == 0600;
}

bool sameFile(const struct stat &left, const struct stat &right) noexcept {
    return left.st_dev == right.st_dev && left.st_ino == right.st_ino;
}

int pollTimeout(Clock::time_point deadline) {
    const auto now = Clock::now();
    if (deadline <= now)
        return 0;
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - now);
    return static_cast<int>(std::min<std::int64_t>(remaining.count(), INT_MAX));
}

void waitFor(int fd, short events, Clock::time_point deadline) {
    pollfd entry{fd, events, 0};
    const int status = poll(&entry, 1, pollTimeout(deadline));
    if (status == 0)
        throw Error(ErrorCode::timeout, "IPC operation timed out");
    if (status < 0) {
        if (errno == EINTR)
            throw Error(ErrorCode::interrupted, "IPC operation interrupted");
        throw Error(ErrorCode::system, "IPC poll failed");
    }
}

} /* namespace octopus::ipc */
