#include "octopus/ipc/server.hpp"

#include "endpoint.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace octopus::ipc {
namespace {

constexpr std::size_t max_connections = 64;
constexpr std::size_t max_pending = 1024 * 1024;
constexpr auto write_timeout = std::chrono::seconds(5);

bool stillOwns(const Endpoint &endpoint, const struct stat &expected) {
    struct stat current{};
    return fstatat(endpoint.directory.get(), socket_name, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
           S_ISSOCK(current.st_mode) && current.st_uid == geteuid() && sameFile(current, expected);
}

Fd acquireLock(const Endpoint &endpoint) {
    Fd lock(openat(endpoint.directory.get(), lock_name,
                   O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600));
    struct stat status{};
    if (!lock || fstat(lock.get(), &status) < 0 || !S_ISREG(status.st_mode) ||
        status.st_uid != geteuid() || (status.st_mode & 07777) != 0600 || status.st_nlink != 1)
        throw Error(ErrorCode::system, "unsafe Octopus lock file");
    if (flock(lock.get(), LOCK_EX | LOCK_NB) < 0) {
        if (errno == EWOULDBLOCK)
            throw Error(ErrorCode::occupied, "another Octopus daemon holds the endpoint lock");
        throw Error(ErrorCode::system, "unable to lock Octopus endpoint");
    }
    struct stat current{};
    if (fstatat(endpoint.directory.get(), lock_name, &current, AT_SYMLINK_NOFOLLOW) < 0 ||
        !sameFile(status, current))
        throw Error(ErrorCode::system, "Octopus lock was replaced");
    return lock;
}

void clearOrphan(const Endpoint &endpoint, const Address &address) {
    struct stat previous{};
    if (fstatat(endpoint.directory.get(), socket_name, &previous, AT_SYMLINK_NOFOLLOW) < 0) {
        if (errno == ENOENT)
            return;
        throw Error(ErrorCode::system, "unable to inspect Octopus endpoint");
    }
    if (!privateSocket(previous))
        throw Error(ErrorCode::system, "existing Octopus endpoint is unsafe");
    const auto probe = localSocket();
    if (connect(probe.get(), reinterpret_cast<const sockaddr *>(&address.value), address.size) == 0)
        throw Error(ErrorCode::occupied, "Octopus endpoint already has a listener");
    if (errno != ECONNREFUSED || !stillOwns(endpoint, previous) ||
        unlinkat(endpoint.directory.get(), socket_name, 0) < 0)
        throw Error(ErrorCode::system, "unable to prove Octopus socket is orphaned");
}

struct Connection {
    explicit Connection(Fd socket) : socket(std::move(socket)) {}

    Fd socket;
    Decoder decoder{Direction::request};
    std::uint64_t last_id = 0;
    std::deque<std::string> pending;
    std::size_t offset = 0;
    Clock::time_point last_progress;
    bool closing = false;
};

/**
 * The executor can enqueue frames here under mailbox_mutex. The poll loop
 * owns the client sockets and moves frames into Connection::pending. Count
 * bytes across both queues, including a partially written frame, so a slow
 * reader remains subject to the same limit after the transfer.
 */
struct Mailbox {
    std::deque<std::string> pending;
    std::size_t bytes = 0;
    bool drop = false;
    bool closing = false;
};

struct InputClosed {};

} /* namespace */

struct Server::Impl {
    Endpoint endpoint = resolveEndpoint(true);
    Fd lock = acquireLock(endpoint);
    Fd listener = localSocket();
    Fd wake{eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
    struct stat socket_stat{};
    bool owns_socket = false;
    std::atomic<bool> stopping{false};
    bool ran = false;
    ConnectionId next_connection = 1;
    std::unordered_map<ConnectionId, Connection> connections;
    std::mutex mailbox_mutex;
    std::unordered_map<ConnectionId, Mailbox> mailboxes;

    ~Impl() {
        if (owns_socket && stillOwns(endpoint, socket_stat))
            unlinkat(endpoint.directory.get(), socket_name, 0);
    }

    void open() {
        if (!wake)
            throw Error(ErrorCode::system, "unable to create IPC wake channel");
        const auto address = endpoint.address();
        /**
         * The process holds the endpoint lock before inspecting an old socket.
         * bind() publishes the pathname, and listen() lets clients connect
         * while this thread is still preparing to enter the poll loop.
         */
        clearOrphan(endpoint, address);
        const auto original_mask = umask(0177);
        const int result =
            bind(listener.get(), reinterpret_cast<const sockaddr *>(&address.value), address.size);
        umask(original_mask);
        if (result < 0)
            throw Error(ErrorCode::system, "unable to bind Octopus socket");
        if (fstatat(endpoint.directory.get(), socket_name, &socket_stat, AT_SYMLINK_NOFOLLOW) < 0 ||
            !privateSocket(socket_stat))
            throw Error(ErrorCode::system, "unable to verify bound Octopus socket");
        owns_socket = true;
        if (listen(listener.get(), static_cast<int>(max_connections)) < 0)
            throw Error(ErrorCode::system, "unable to listen on Octopus socket");
    }

    void notify() {
        const std::uint64_t ready = 1;
        while (write(wake.get(), &ready, sizeof(ready)) < 0 && errno == EINTR) {
        }
    }

    void drainWake() {
        std::uint64_t count;
        while (read(wake.get(), &count, sizeof(count)) < 0 && errno == EINTR) {
        }
    }

    void disconnect(ConnectionId id, const Disconnected &disconnected) {
        {
            std::lock_guard<std::mutex> guard(mailbox_mutex);
            mailboxes.erase(id);
        }
        connections.erase(id);
        if (disconnected)
            disconnected(id);
    }

    void acceptConnections() {
        for (std::size_t attempt = 0; attempt < 8; ++attempt) {
            /**
             * accept4() takes a queued Client::connect() from the listener. The
             * listener remains open for later clients. This descriptor is
             * private to the accepted connection and is checked before reads.
             */
            Fd socket(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
            if (!socket) {
                if (errno == EINTR || errno == ECONNABORTED)
                    continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK)
                    throw Error(ErrorCode::system, "Octopus socket accept failed");
                return;
            }
            if (connections.size() >= max_connections || !sameUser(socket.get()))
                continue;
            if (next_connection == 0)
                throw Error(ErrorCode::system, "IPC connection IDs exhausted");
            const auto id = next_connection++;
            connections.try_emplace(id, std::move(socket));
            std::lock_guard<std::mutex> guard(mailbox_mutex);
            mailboxes.try_emplace(id);
        }
    }

    void transfer(const Disconnected &disconnected) {
        std::vector<ConnectionId> dropped;
        const auto now = Clock::now();
        {
            std::lock_guard<std::mutex> guard(mailbox_mutex);
            for (auto &[id, connection] : connections) {
                auto &mailbox = mailboxes.at(id);
                connection.closing = mailbox.closing;
                if (mailbox.drop || (mailbox.closing && mailbox.bytes == 0) ||
                    (!connection.pending.empty() &&
                     now - connection.last_progress >= write_timeout)) {
                    dropped.push_back(id);
                    continue;
                }
                if (!connection.pending.empty() || mailbox.pending.empty())
                    continue;
                connection.last_progress = now;
                connection.pending.swap(mailbox.pending);
            }
        }
        for (const auto id : dropped)
            disconnect(id, disconnected);
    }

    void requireInput(ConnectionId id) {
        std::lock_guard<std::mutex> guard(mailbox_mutex);
        const auto &mailbox = mailboxes.at(id);
        if (mailbox.drop)
            throw Error(ErrorCode::disconnected, "IPC connection dropped");
        if (mailbox.closing)
            throw InputClosed{};
    }

    /**
     * For example, {"version":1,"type":"turn","request_id":4,"payload":{"text":"Hello","epoch":2}}\n
     * becomes one Turn message for the handler of the accepted connection.
     */
    bool readOnce(ConnectionId id, Connection &connection, const Handler &handle) {
        std::array<char, 8192> bytes;
        const auto count = recv(connection.socket.get(), bytes.data(), bytes.size(), 0);
        if (count <= 0)
            return count != 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        try {
            connection.decoder.push(
                {bytes.data(), static_cast<std::size_t>(count)}, [&](Message message) {
                    requireInput(id);
                    /**
                     * New requests advance the connection's sequence. Cancel
                     * and ApprovalReply reuse the ID of work already admitted.
                     */
                    if (!isControl(message.type)) {
                        if (message.request_id <= connection.last_id)
                            throw Error(ErrorCode::protocol, "non-increasing IPC request ID");
                        connection.last_id = message.request_id;
                    }
                    handle(id, message);
                    requireInput(id);
                });
        } catch (const InputClosed &) {
            connection.closing = true;
        } catch (const Error &) {
            return false;
        }
        return true;
    }

    bool writeOnce(ConnectionId id, Connection &connection) {
        if (connection.pending.empty())
            return true;
        const auto &frame = connection.pending.front();
        const auto count = send(connection.socket.get(), frame.data() + connection.offset,
                                frame.size() - connection.offset, MSG_NOSIGNAL);
        if (count <= 0)
            return count != 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
        connection.last_progress = Clock::now();
        connection.offset += static_cast<std::size_t>(count);
        if (connection.offset != frame.size())
            return true;

        const auto size = frame.size();
        connection.offset = 0;
        connection.pending.pop_front();
        std::lock_guard<std::mutex> guard(mailbox_mutex);
        mailboxes.at(id).bytes -= size;
        return true;
    }

    void runOnce(const Handler &handle, const Disconnected &disconnected, int signal_fd,
                 const SignalHandler &signal) {
        transfer(disconnected);
        /**
         * eventfd wakes poll when another thread posts output or stops the
         * server. The listener signals new clients, and signal_fd carries
         * daemon lifecycle signals alongside the established connections.
         */
        std::vector<pollfd> entries{
            {wake.get(), POLLIN, 0}, {listener.get(), POLLIN, 0}, {signal_fd, POLLIN, 0}};
        std::vector<ConnectionId> ids;
        auto deadline = Clock::now() + write_timeout;
        for (const auto &[id, connection] : connections) {
            short events = connection.closing ? 0 : POLLIN;
            if (!connection.pending.empty()) {
                events |= POLLOUT;
                deadline = std::min(deadline, connection.last_progress + write_timeout);
            }
            entries.push_back({connection.socket.get(), events, 0});
            ids.push_back(id);
        }
        if (poll(entries.data(), entries.size(), pollTimeout(deadline)) < 0) {
            if (errno != EINTR)
                throw Error(ErrorCode::system, "Octopus socket poll failed");
            return;
        }
        if (entries[2].revents && signal)
            signal();
        if (stopping.load())
            return;
        if (entries[0].revents) {
            drainWake();
            transfer(disconnected);
        }
        if (entries[1].revents & (POLLERR | POLLHUP | POLLNVAL))
            throw Error(ErrorCode::system, "Octopus listener became unavailable");
        if (entries[1].revents & POLLIN)
            acceptConnections();
        for (std::size_t index = 0; index < ids.size() && !stopping.load(); ++index) {
            const auto id = ids[index];
            const auto found = connections.find(id);
            if (found == connections.end())
                continue;
            const auto events = entries[index + 3].revents;
            auto &connection = found->second;
            if ((events & (POLLERR | POLLHUP | POLLNVAL)) ||
                ((events & POLLIN) && !connection.closing && !readOnce(id, connection, handle)) ||
                ((events & POLLOUT) && !writeOnce(id, connection)))
                disconnect(id, disconnected);
        }
    }
};

Server::Server() : impl_(std::make_unique<Impl>()) { impl_->open(); }

Server::~Server() = default;

void Server::run(const Handler &handle, const Disconnected &disconnected, int signal_fd,
                 const SignalHandler &signal) {
    auto &state = *impl_;
    if (state.ran)
        throw Error(ErrorCode::system, "IPC server can only run once");
    state.ran = true;
    const auto close_connections = [&] {
        state.listener = {};
        while (!state.connections.empty())
            state.disconnect(state.connections.begin()->first, disconnected);
    };
    try {
        while (!state.stopping.load())
            state.runOnce(handle, disconnected, signal_fd, signal);
    } catch (...) {
        close_connections();
        throw;
    }
    close_connections();
}

bool Server::post(ConnectionId connection, const Message &message) {
    return enqueue(connection, message, false);
}

bool Server::reject(ConnectionId connection, const Message &error) {
    return error.type == Type::Error && enqueue(connection, error, true);
}

/**
 * For example, replying to Ping request 1 queues the following NDJSON line
 * on that client's mailbox before the loop can write it to the socket:
 * {"version":1,"type":"pong","request_id":1,"payload":{}}\n
 */
bool Server::enqueue(ConnectionId connection, const Message &message, bool close_after_write) {
    auto &state = *impl_;
    if (state.stopping.load())
        return false;
    std::string frame;
    try {
        frame = encode(message);
    } catch (const Error &) {
        /* Treat an unencodable frame as a delivery failure under the mailbox lock. */
    }
    bool accepted = false;
    {
        std::lock_guard<std::mutex> guard(state.mailbox_mutex);
        const auto found = state.mailboxes.find(connection);
        if (found == state.mailboxes.end() || found->second.drop || found->second.closing)
            return false;
        auto &mailbox = found->second;
        if (frame.empty() || frame.size() > max_pending - mailbox.bytes)
            mailbox.drop = true;
        else {
            const auto size = frame.size();
            mailbox.pending.push_back(std::move(frame));
            mailbox.bytes += size;
            mailbox.closing = close_after_write;
            accepted = true;
        }
    }
    state.notify();
    return accepted;
}

void Server::drop(ConnectionId connection) {
    auto &state = *impl_;
    {
        std::lock_guard<std::mutex> guard(state.mailbox_mutex);
        const auto found = state.mailboxes.find(connection);
        if (found == state.mailboxes.end())
            return;
        found->second.drop = true;
    }
    state.notify();
}

void Server::stop() {
    impl_->stopping.store(true);
    impl_->notify();
}

const std::string &Server::endpointPath() const noexcept { return impl_->endpoint.path; }

bool Server::usedFallback() const noexcept { return impl_->endpoint.fallback; }

} /* namespace octopus::ipc */
