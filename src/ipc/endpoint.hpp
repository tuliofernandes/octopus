#pragma once

#include "octopus/ipc/protocol.hpp"

#include <chrono>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

namespace octopus::ipc {

using Clock = std::chrono::steady_clock;

class Fd {
  public:
    Fd() = default;
    explicit Fd(int fd);
    ~Fd();
    Fd(Fd &&other) noexcept;
    Fd &operator=(Fd &&other) noexcept;

    int get() const noexcept { return fd_; }

    explicit operator bool() const noexcept { return fd_ >= 0; }

  private:
    int fd_ = -1;
};

struct Address {
    sockaddr_un value{};
    socklen_t size = 0;
};

struct Endpoint {
    std::string path;
    bool fallback = false;
    Fd directory;
    Address address() const;
};

Endpoint resolveEndpoint(bool create_fallback);
Fd localSocket();
bool sameUser(int fd) noexcept;
bool privateSocket(const struct stat &status) noexcept;
bool sameFile(const struct stat &left, const struct stat &right) noexcept;
int pollTimeout(Clock::time_point deadline);
void waitFor(int fd, short events, Clock::time_point deadline);

inline constexpr char socket_name[] = "octopus.sock";
inline constexpr char lock_name[] = "octopus.lock";

} /* namespace octopus::ipc */
