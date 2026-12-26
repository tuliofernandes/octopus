#include "octopus/ipc/client.hpp"

#include "endpoint.hpp"

#include <array>
#include <cerrno>
#include <deque>
#include <fcntl.h>
#include <poll.h>

namespace octopus::ipc {
namespace {

[[noreturn]] void connectionError(int code) {
    if (code == ENOENT || code == ECONNREFUSED)
        throw Error(ErrorCode::absent, "Octopus daemon is absent; start octopusd");
    if (code == EINTR)
        throw Error(ErrorCode::interrupted, "IPC connection interrupted");
    throw Error(ErrorCode::system, "unable to connect to Octopus daemon");
}

} /* namespace */

struct Client::Impl {
    Fd socket;
    Decoder decoder{Direction::response};
    std::deque<Message> messages;
    std::string path;
    bool fallback = false;
};

Client::Client() : impl_(std::make_unique<Impl>()) {}

Client::~Client() = default;
Client::Client(Client &&) noexcept = default;
Client &Client::operator=(Client &&) noexcept = default;

void Client::connect(std::chrono::milliseconds timeout) {
    impl_->socket = {};
    impl_->decoder = Decoder(Direction::response);
    impl_->messages.clear();
    auto endpoint = resolveEndpoint(false);
    impl_->path = endpoint.path;
    impl_->fallback = endpoint.fallback;
    if (!endpoint.directory)
        connectionError(ENOENT);

    struct stat status{};
    if (fstatat(endpoint.directory.get(), socket_name, &status, AT_SYMLINK_NOFOLLOW) < 0)
        connectionError(errno);
    if (!privateSocket(status))
        throw Error(ErrorCode::system, "unsafe Octopus socket");
    auto socket = localSocket();
    const auto address = endpoint.address();
    /**
     * This is the CLI end of the public connection. The daemon binds the same
     * socket name in Server::Impl::open() and calls accept4() on its listener.
     * A nonblocking connect may finish asynchronously, so poll for writability
     * and read SO_ERROR before treating that case as connected.
     */
    if (::connect(socket.get(), reinterpret_cast<const sockaddr *>(&address.value), address.size) <
        0) {
        if (errno != EINPROGRESS)
            connectionError(errno);
        waitFor(socket.get(), POLLOUT, Clock::now() + timeout);
        int error = 0;
        socklen_t size = sizeof(error);
        if (getsockopt(socket.get(), SOL_SOCKET, SO_ERROR, &error, &size) < 0)
            connectionError(errno);
        if (error)
            connectionError(error);
    }
    /**
     * Compare the socket inode before and after connect and check the peer's
     * UID. Publish the descriptor only after both checks pass.
     */
    struct stat confirmed{};
    if (!sameUser(socket.get()) ||
        fstatat(endpoint.directory.get(), socket_name, &confirmed, AT_SYMLINK_NOFOLLOW) < 0 ||
        !privateSocket(confirmed) || !sameFile(status, confirmed))
        throw Error(ErrorCode::system, "Octopus peer identity could not be verified");
    impl_->socket = std::move(socket);
}

/**
 * A Ping message with request ID 1 becomes these UTF-8 bytes, including LF:
 * {"version":1,"type":"ping","request_id":1,"payload":{}}\n
 * The stream may accept only part of this line in one write.
 */
void Client::send(const Message &message, std::chrono::milliseconds timeout) {
    if (!impl_->socket)
        throw Error(ErrorCode::disconnected, "IPC connection is closed");
    const auto frame = encode(message);
    const auto deadline = Clock::now() + timeout;
    std::size_t offset = 0;
    try {
        bool attempted = false;
        while (offset < frame.size()) {
            if (attempted && timeout.count() > 0 && Clock::now() >= deadline)
                throw Error(ErrorCode::timeout, "IPC write timed out");
            attempted = true;
            waitFor(impl_->socket.get(), POLLOUT, deadline);
            const auto count = ::send(impl_->socket.get(), frame.data() + offset,
                                      frame.size() - offset, MSG_NOSIGNAL);
            if (count > 0) {
                offset += static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0 && errno == EINTR)
                throw Error(ErrorCode::interrupted, "IPC write interrupted");
            if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
                throw Error(ErrorCode::disconnected, "IPC connection closed during write");
        }
    } catch (const Error &error) {
        if (offset || error.code == ErrorCode::disconnected || error.code == ErrorCode::system)
            impl_->socket = {};
        throw;
    }
}

/**
 * The bytes for the matching reply might arrive in several reads:
 * {"version":1,"type":"pong","request_id":1,"payload":{}}\n
 * Complete decoded messages wait in the queue until the caller takes them.
 */
Message Client::receive(std::chrono::milliseconds timeout) {
    auto &state = *impl_;
    const auto deadline = Clock::now() + timeout;
    bool attempted = false;
    while (state.messages.empty()) {
        if (attempted && timeout.count() > 0 && Clock::now() >= deadline)
            throw Error(ErrorCode::timeout, "IPC read timed out");
        attempted = true;
        if (!state.socket)
            throw Error(ErrorCode::disconnected, "IPC connection is closed");
        waitFor(state.socket.get(), POLLIN, deadline);
        std::array<char, 8192> bytes;
        const auto count = recv(state.socket.get(), bytes.data(), bytes.size(), 0);
        if (count > 0) {
            try {
                state.decoder.push(
                    {bytes.data(), static_cast<std::size_t>(count)},
                    [&](Message message) { state.messages.push_back(std::move(message)); });
            } catch (const Error &) {
                state.messages.clear();
                state.socket = {};
                throw;
            }
            continue;
        }
        if (count == 0) {
            state.socket = {};
            state.decoder.finish();
            throw Error(ErrorCode::disconnected, "Octopus daemon closed the connection");
        }
        if (errno == EINTR)
            throw Error(ErrorCode::interrupted, "IPC read interrupted");
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            state.socket = {};
            throw Error(ErrorCode::disconnected, "IPC connection closed during read");
        }
    }
    auto message = std::move(state.messages.front());
    state.messages.pop_front();
    return message;
}

int Client::descriptor() const noexcept { return impl_->socket.get(); }

bool Client::buffered() const noexcept { return !impl_->messages.empty(); }

const std::string &Client::endpointPath() const noexcept { return impl_->path; }

bool Client::usedFallback() const noexcept { return impl_->fallback; }

} /* namespace octopus::ipc */
