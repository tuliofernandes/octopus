#include "octopus/tool/resources.hpp"

#include <fcntl.h>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace octopus::tool {

namespace fs = std::filesystem;

namespace {

fs::path runningExecutable() {
#if defined(__linux__)
    const fs::path image("/proc/self/exe");
    const auto path = fs::read_symlink(image);
    if (!path.is_absolute())
        throw std::runtime_error("cannot identify the running executable");
    const auto canonical = fs::canonical(path);
    if (!fs::equivalent(canonical, image))
        throw std::runtime_error("cannot identify the running executable");
    return canonical;
#else
    throw std::runtime_error("running executable resolution is unavailable on this platform");
#endif
}

fs::path resourceRootAt(const fs::path &executable) {
    const auto directory = executable.parent_path();
    const auto adjacent = directory / "share/octopus/tools";
    const bool has_adjacent = fs::is_directory(adjacent);
    if (directory.filename() == "bin") {
        const auto installed = directory.parent_path() / "share/octopus/tools";
        if (fs::is_directory(installed)) {
            if (has_adjacent)
                throw std::runtime_error("ambiguous tool resource directories for " +
                                         executable.string());
            return installed;
        }
    }
    if (has_adjacent)
        return adjacent;
    throw std::runtime_error("tool resource directory not found for " + executable.string());
}

#if defined(__linux__)
class Directory {
  public:
    explicit Directory(int fd) : fd_(fd) {}

    ~Directory() {
        if (fd_ >= 0)
            close(fd_);
    }

    Directory(const Directory &) = delete;
    Directory &operator=(const Directory &) = delete;

    int get() const { return fd_; }

    int release() { return std::exchange(fd_, -1); }

    void advance(Directory &next) { std::swap(fd_, next.fd_); }

  private:
    int fd_;
};

void requireTrustedDirectory(int fd) {
    struct stat status{};
    if (fstat(fd, &status) != 0 || !S_ISDIR(status.st_mode) ||
        (status.st_uid != 0 && status.st_uid != geteuid()) ||
        (status.st_mode & (S_IWGRP | S_IWOTH)))
        throw std::runtime_error("untrusted Octopus tool resource directory");
}

int openTrustedRoot(const fs::path &root) {
    const auto prefix = root.parent_path().parent_path().parent_path();
    if (!root.is_absolute() || root.filename() != "tools" ||
        root.parent_path().filename() != "octopus" ||
        root.parent_path().parent_path().filename() != "share")
        throw std::runtime_error("invalid Octopus tool resource location");

    constexpr auto flags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    Directory current(open("/", flags));
    if (current.get() < 0)
        throw std::runtime_error("cannot open filesystem root");
    fs::path traversed("/");
    /* The installation prefix is trusted by ownership and mode. Open each
     * ancestor without following links and keep the resulting catalog pinned. */
    bool within_prefix = traversed == prefix;
    if (within_prefix)
        requireTrustedDirectory(current.get());
    for (const auto &component : root.relative_path()) {
        if (component.empty() || component == "." || component == ".." ||
            component.native().find('\0') != std::string::npos)
            throw std::runtime_error("invalid Octopus tool resource path");
        Directory next(openat(current.get(), component.c_str(), flags));
        if (next.get() < 0)
            throw std::runtime_error("cannot open Octopus tool resource directory");
        traversed /= component;
        within_prefix = within_prefix || traversed == prefix;
        if (within_prefix)
            requireTrustedDirectory(next.get());
        current.advance(next);
    }
    if (!within_prefix)
        throw std::runtime_error("invalid Octopus tool resource prefix");
    return current.release();
}
#else
int openTrustedRoot(const fs::path &) {
    throw std::runtime_error("trusted Octopus tool catalog is unavailable on this platform");
}
#endif

} /* namespace */

fs::path resourceRoot(const fs::path &executable) {
    if (!executable.is_absolute())
        throw std::runtime_error("tool resource lookup requires an absolute executable path");
    return resourceRootAt(fs::canonical(executable));
}

fs::path resourceRoot() { return resourceRootAt(runningExecutable()); }

TrustedToolRoot::TrustedToolRoot(const fs::path &root) : fd_(openTrustedRoot(root)) {}

TrustedToolRoot::~TrustedToolRoot() {
    if (fd_ >= 0)
        close(fd_);
}

fs::path TrustedToolRoot::anchoredPath() const {
    return fs::path("/proc/self/fd") / std::to_string(fd_) / ".";
}

} /* namespace octopus::tool */
