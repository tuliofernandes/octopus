#pragma once

#include "octopus/ipc/protocol.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace octopus::ipc {

using ConnectionId = std::uint64_t;

class Server {
  public:
    using Handler = std::function<void(ConnectionId, const Message &)>;
    using Disconnected = std::function<void(ConnectionId)>;
    using SignalHandler = std::function<void()>;

    /* Binds the endpoint before the caller starts any threads. */
    Server();
    ~Server();

    void run(const Handler &handle, const Disconnected &disconnected, int signal_fd = -1,
             const SignalHandler &signal = {});
    bool post(ConnectionId connection, const Message &message);
    /* Queues a final error and closes after pending output drains. */
    bool reject(ConnectionId connection, const Message &error);
    void drop(ConnectionId connection);
    void stop();

    const std::string &endpointPath() const noexcept;
    bool usedFallback() const noexcept;

  private:
    bool enqueue(ConnectionId connection, const Message &message, bool close_after_write);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} /* namespace octopus::ipc */
