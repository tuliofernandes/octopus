#pragma once

#include "octopus/ipc/protocol.hpp"

#include <chrono>
#include <memory>
#include <string>

namespace octopus::ipc {

class Client {
  public:
    Client();
    ~Client();
    Client(Client &&) noexcept;
    Client &operator=(Client &&) noexcept;

    void connect(std::chrono::milliseconds timeout);
    void send(const Message &message, std::chrono::milliseconds timeout);
    Message receive(std::chrono::milliseconds timeout);

    int descriptor() const noexcept;
    bool buffered() const noexcept;
    const std::string &endpointPath() const noexcept;
    bool usedFallback() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace octopus::ipc */
