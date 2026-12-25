#include "octopus/infra/os/process.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <utility>

extern char **environ;

namespace octopus::infra::os {

namespace {

void check(int error, const char *operation) {
    if (error)
        throw std::system_error(error, std::generic_category(), operation);
}

class Fd {
  public:
    explicit Fd(int fd = -1) noexcept : fd_(fd) {}

    Fd(const Fd &) = delete;
    Fd &operator=(const Fd &) = delete;

    Fd(Fd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}

    Fd &operator=(Fd &&other) noexcept {
        if (this != &other) {
            reset();
            fd_ = std::exchange(other.fd_, -1);
        }
        return *this;
    }

    ~Fd() noexcept { reset(); }

    int get() const { return fd_; }

    void reset() noexcept {
        /* Linux close releases the descriptor even on EINTR; never retry. */
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

  private:
    int fd_;
};

std::array<Fd, 2> makePipe() {
    int raw[2];
#if defined(__linux__)
    if (pipe2(raw, O_CLOEXEC) < 0)
#else
    if (pipe(raw) < 0)
#endif
        check(errno, "pipe");
    std::array<Fd, 2> result{Fd(raw[0]), Fd(raw[1])};
    for (auto &fd : result) {
        if (fd.get() <= 2) {
            int normalized = fcntl(fd.get(), F_DUPFD_CLOEXEC, 3);
            if (normalized < 0)
                check(errno, "fcntl duplicate");
            fd = Fd(normalized);
        }
        if (fcntl(fd.get(), F_SETFD, FD_CLOEXEC) < 0)
            check(errno, "fcntl cloexec");
    }
    int flags = fcntl(result[0].get(), F_GETFL);
    if (flags < 0 || fcntl(result[0].get(), F_SETFL, flags | O_NONBLOCK) < 0)
        check(errno, "fcntl nonblock");
    return result;
}

struct Actions {
    posix_spawn_file_actions_t value;

    Actions() { check(posix_spawn_file_actions_init(&value), "spawn actions init"); }

    ~Actions() { posix_spawn_file_actions_destroy(&value); }

    Actions(const Actions &) = delete;
    Actions &operator=(const Actions &) = delete;
};

struct Attributes {
    posix_spawnattr_t value;

    Attributes() { check(posix_spawnattr_init(&value), "spawn attributes init"); }

    ~Attributes() { posix_spawnattr_destroy(&value); }

    Attributes(const Attributes &) = delete;
    Attributes &operator=(const Attributes &) = delete;
};

class Child {
  public:
    explicit Child(pid_t pid) noexcept : pid_(pid) {}

    Child(const Child &) = delete;
    Child &operator=(const Child &) = delete;

    Child(Child &&other) noexcept : pid_(std::exchange(other.pid_, -1)) {}

    Child &operator=(Child &&) = delete;

    ~Child() noexcept {
        if (pid_ > 0) {
            kill(-pid_, SIGKILL);
            int status;
            while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
            }
        }
    }

    bool reap(int &status) {
        pid_t result = waitpid(pid_, &status, WNOHANG);
        if (result == pid_) {
            pid_ = -1;
            return true;
        }
        if (result < 0 && errno != EINTR) {
            const int error = errno;
            if (error == ECHILD)
                pid_ = -1;
            check(error, "waitpid");
        }
        return false;
    }

    void wait() {
        if (pid_ <= 0)
            return;
        int status;
        pid_t result;
        do {
            result = waitpid(pid_, &status, 0);
        } while (result < 0 && errno == EINTR);
        const int error = result < 0 ? errno : 0;
        if (result > 0 || error == ECHILD)
            pid_ = -1;
        check(error, "cleanup waitpid");
    }

    void terminate() {
        if (pid_ > 0 && kill(-pid_, SIGKILL) < 0 && errno != ESRCH)
            check(errno, "kill process group");
    }

  private:
    pid_t pid_;
};

struct Capture {
    std::string text;
    bool truncated = false;

    std::size_t lines = 0;

    void append(const char *data, std::size_t size) {
        for (std::size_t i = 0; i < size; ++i) {
            if (text.size() == 8192 || lines == 200) {
                truncated = true;
                return;
            }
            text.push_back(data[i]);
            if (data[i] == '\n')
                ++lines;
        }
    }

    void normalize() {
        std::string normalized;
        for (std::size_t i = 0; i < text.size();) {
            const auto lead = static_cast<unsigned char>(text[i]);
            std::size_t width = lead < 0x80                    ? 1
                                : lead >= 0xc2 && lead <= 0xdf ? 2
                                : lead >= 0xe0 && lead <= 0xef ? 3
                                : lead >= 0xf0 && lead <= 0xf4 ? 4
                                                               : 0;
            bool valid = width && i + width <= text.size();
            for (std::size_t j = 1; valid && j < width; ++j) {
                auto byte = static_cast<unsigned char>(text[i + j]);
                valid = byte >= 0x80 && byte <= 0xbf;
                if (j == 1)
                    valid = valid && !(lead == 0xe0 && byte < 0xa0) &&
                            !(lead == 0xed && byte >= 0xa0) && !(lead == 0xf0 && byte < 0x90) &&
                            !(lead == 0xf4 && byte >= 0x90);
            }
            if (truncated && width && i + width > text.size())
                break;
            const std::string piece = valid ? text.substr(i, width) : "\xef\xbf\xbd";
            if (normalized.size() + piece.size() > 8192) {
                truncated = true;
                break;
            }
            normalized += piece;
            i += valid ? width : 1;
        }
        text = std::move(normalized);
    }
};

} /* namespace */

ExecutionContext::ExecutionContext(const std::string &cwd) {
    if (cwd.empty() || cwd.front() != '/' || cwd.find('\0') != std::string::npos)
        throw std::invalid_argument("cwd must be an absolute directory");
    directory_ = std::filesystem::canonical(cwd).string();
    environment_ = {"PATH=/usr/bin:/bin", "LANG=C", "PWD=" + directory_};
    if (const char *home = std::getenv("HOME"); home && *home == '/') {
        struct stat status{};
        if (stat(home, &status) == 0 && S_ISDIR(status.st_mode) && status.st_uid == geteuid())
            environment_.emplace_back(std::string("HOME=") + home);
    }
    Fd directory(open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (directory.get() < 0)
        check(errno, "open session cwd");
    descriptor_ = fcntl(directory.get(), F_DUPFD_CLOEXEC, 3);
    if (descriptor_ < 0)
        check(errno, "pin session cwd");
    if (!matches()) {
        close(descriptor_);
        check(ESTALE, "pin session cwd");
    }
}

ExecutionContext::~ExecutionContext() { close(descriptor_); }

bool ExecutionContext::supported() noexcept {
#ifdef OCTOPUS_HAS_SPAWN_CONTEXT
    return true;
#else
    return false;
#endif
}

bool ExecutionContext::matches() const noexcept {
    struct stat pinned{}, named{};
    return fstat(descriptor_, &pinned) == 0 && lstat(directory_.c_str(), &named) == 0 &&
           S_ISDIR(named.st_mode) && pinned.st_dev == named.st_dev && pinned.st_ino == named.st_ino;
}

ProcessOutput runImpl(const ProcessRequest &request, const core::CancellationToken *cancellation,
                      const OutputObserver &observer) {
    auto cancelledBeforeLaunch = [] {
        ProcessOutput result;
        result.cancelled = true;
        return result;
    };
    if (cancellation && cancellation->isCancellationRequested())
        return cancelledBeforeLaunch();

    auto output = makePipe();
    auto error = makePipe();
    std::vector<std::string> environment;
    if (request.context) {
        if (!ExecutionContext::supported())
            check(ENOTSUP, "secure process context");
        environment = request.context->environment();
    } else {
        for (char **entry = environ; *entry; ++entry)
            environment.emplace_back(*entry);
    }
    std::vector<char *> envp;
    for (auto &entry : environment)
        envp.push_back(entry.data());
    envp.push_back(nullptr);
    std::vector<std::string> arguments{request.program};
    arguments.insert(arguments.end(), request.args.begin(), request.args.end());
    std::vector<char *> argv;
    for (auto &arg : arguments)
        argv.push_back(arg.data());
    argv.push_back(nullptr);
    Actions actions;
    Attributes attributes;
    check(posix_spawn_file_actions_addopen(&actions.value, 0, "/dev/null", O_RDONLY, 0),
          "spawn stdin");
    check(posix_spawn_file_actions_adddup2(&actions.value, output[1].get(), 1), "spawn stdout");
    check(posix_spawn_file_actions_adddup2(&actions.value, error[1].get(), 2), "spawn stderr");
#ifdef OCTOPUS_HAS_SPAWN_CONTEXT
    if (request.context) {
        check(posix_spawn_file_actions_addfchdir_np(&actions.value, request.context->descriptor()),
              "spawn cwd");
        check(posix_spawn_file_actions_addclosefrom_np(&actions.value, 3), "spawn closefrom");
    } else
#endif
        for (const auto *pipe : {&output, &error})
            for (const auto &fd : *pipe)
                check(posix_spawn_file_actions_addclose(&actions.value, fd.get()), "spawn close");
    sigset_t mask, defaults;
    sigemptyset(&mask);
    sigemptyset(&defaults);
    for (int signal : {SIGINT, SIGTERM, SIGPIPE})
        sigaddset(&defaults, signal);
    check(posix_spawnattr_setsigmask(&attributes.value, &mask), "spawn signal mask");
    check(posix_spawnattr_setsigdefault(&attributes.value, &defaults), "spawn signal defaults");
    check(posix_spawnattr_setpgroup(&attributes.value, 0), "spawn group");
    check(posix_spawnattr_setflags(&attributes.value, POSIX_SPAWN_SETPGROUP |
                                                          POSIX_SPAWN_SETSIGMASK |
                                                          POSIX_SPAWN_SETSIGDEF),
          "spawn flags");
    pid_t pid;
    if (request.context && !request.context->matches())
        check(ESTALE, "session cwd changed");
    if (cancellation && cancellation->isCancellationRequested())
        return cancelledBeforeLaunch();
    check(posix_spawnp(&pid, request.program.c_str(), &actions.value, &attributes.value,
                       argv.data(), envp.data()),
          "posix_spawnp");
    Child child(pid);
    output[1].reset();
    error[1].reset();
    try {
        Capture captures[2];
        Fd *readers[] = {&output[0], &error[0]};
        bool cancelled = false, done = false, incomplete = false;
        int status = 0;
        std::array<char, 4096> buffer;
        auto drain = [&](int index, std::size_t budget) {
            auto &reader = *readers[index];
            while (reader.get() >= 0 && budget) {
                auto count = read(reader.get(), buffer.data(), std::min(budget, buffer.size()));
                if (count > 0) {
                    captures[index].append(buffer.data(), static_cast<std::size_t>(count));
                    if (observer)
                        observer(index == 0 ? ProcessStream::Stdout : ProcessStream::Stderr,
                                 std::string(buffer.data(), static_cast<std::size_t>(count)));
                    budget -= static_cast<std::size_t>(count);
                    continue;
                }
                if (count == 0) {
                    reader.reset();
                    return;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                    return;
                check(errno, "read");
            }
        };
        while (!done) {
            done = child.reap(status);
            if (done)
                break;
            if (cancellation && cancellation->isCancellationRequested() && !cancelled) {
                child.terminate();
                cancelled = true;
            }
            pollfd descriptors[] = {{readers[0]->get(), POLLIN, 0}, {readers[1]->get(), POLLIN, 0}};
            int ready = poll(descriptors, 2, 50);
            if (ready < 0 && errno != EINTR)
                check(errno, "poll");
            for (int i = 0; i < 2; ++i) {
                if (descriptors[i].revents & POLLNVAL)
                    throw std::system_error(EBADF, std::generic_category(), "poll");
                if (descriptors[i].revents & (POLLIN | POLLHUP | POLLERR))
                    drain(i, 16384);
            }
        }
        for (int i = 0; i < 2; ++i) {
            drain(i, 8193);
            incomplete |= readers[i]->get() >= 0;
            readers[i]->reset();
        }
        for (auto &capture : captures)
            capture.normalize();
        ProcessOutput result;
        if (WIFEXITED(status))
            result.exit_code = WEXITSTATUS(status);
        if (WIFSIGNALED(status))
            result.signal = WTERMSIG(status);
        result.stdout_text = std::move(captures[0].text);
        result.stderr_text = std::move(captures[1].text);
        result.stdout_truncated = captures[0].truncated;
        result.stderr_truncated = captures[1].truncated;
        result.capture_incomplete = incomplete;
        result.cancelled = cancelled;
        return result;
    } catch (...) {
        try {
            child.terminate();
            output[0].reset();
            error[0].reset();
            child.wait();
        } catch (...) {
            /* Child and descriptor guards complete cleanup while preserving the original error. */
        }
        throw;
    }
}

ProcessResult runProcess(const ProcessRequest &request, const core::CancellationToken *cancellation,
                         const OutputObserver &observer) {
    try {
        return runImpl(request, cancellation, observer);
    } catch (const std::system_error &error) {
        std::string detail = error.what();
        return ProcessError{detail.substr(0, detail.find(':')), error.code(), std::move(detail)};
    }
}

} /* namespace octopus::infra::os */
