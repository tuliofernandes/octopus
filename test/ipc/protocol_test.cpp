#include "octopus/ipc/client.hpp"
#include "octopus/ipc/protocol.hpp"
#include "octopus/ipc/server.hpp"

#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <optional>
#include <sys/socket.h>
#include <thread>
#include <vector>

using namespace octopus::ipc;

TEST_CASE("IPC decodes fragmented and consecutive frames", "[ipc]") {
    Decoder decoder(Direction::request);
    std::vector<Message> messages;
    const auto emit = [&](Message message) { messages.push_back(std::move(message)); };
    const auto ask = encode({Type::Ask, 1, {{"text", "Olá\nmundo"}}});
    for (char byte : ask)
        decoder.push(std::string_view(&byte, 1), emit);
    decoder.push(encode({Type::Ping, 2}) + encode({Type::Status, 3}), emit);
    REQUIRE(messages.size() == 3);
    CHECK(messages[0].payload.at("text") == "Olá\nmundo");
    CHECK(messages[1].type == Type::Ping);
    CHECK(messages[2].request_id == 3);
    CHECK_NOTHROW(decoder.finish());
}

TEST_CASE("IPC rejects malformed and oversized frames", "[ipc]") {
    Decoder decoder(Direction::request);
    const auto emit = [](Message) {};
    const auto probe = encode({Type::Ask, 1, {{"text", ""}}}).size();

    SECTION("boundary includes newline") {
        CHECK_NOTHROW(decoder.push(
            encode({Type::Ask, 1, {{"text", std::string(max_frame_size - probe, 'x')}}}), emit));
        CHECK_THROWS_AS(
            encode({Type::Ask, 1, {{"text", std::string(max_frame_size - probe + 1, 'x')}}}),
            Error);
        CHECK_THROWS_AS(decoder.push(std::string(max_frame_size, 'x'), emit), Error);
    }
    SECTION("duplicate nested key") {
        CHECK_THROWS_AS(
            decoder.push(
                R"({"version":1,"type":"ask","request_id":1,"payload":{"text":"a","text":"b"}})"
                "\n",
                emit),
            Error);
    }
    SECTION("unsupported version and direction") {
        CHECK_THROWS_AS(decoder.push(R"({"version":2,"type":"ping","request_id":1,"payload":{}})"
                                     "\n",
                                     emit),
                        Error);
        Decoder response_decoder(Direction::response);
        CHECK_THROWS_AS(response_decoder.push(encode({Type::Ping, 1}), emit), Error);
    }
    SECTION("UTF-8") {
        auto frame = encode({Type::Ask, 1, {{"text", "MARKER"}}});
        frame.replace(frame.find("MARKER"), 6, "\xff");
        CHECK_THROWS_AS(decoder.push(frame, emit), Error);
    }
    SECTION("nesting") {
        const auto deep_array = std::string(50, '[') + "0" + std::string(50, ']');
        CHECK_THROWS_AS(decoder.push(R"({"version":1,"type":"ask","request_id":1,"payload":{"a":)" +
                                         deep_array + "}}\n",
                                     emit),
                        Error);
    }
    SECTION("truncated EOF") {
        decoder.push("{", emit);
        CHECK_THROWS_AS(decoder.finish(), Error);
    }
}

namespace {

using namespace std::chrono_literals;

class RuntimeDirectory {
  public:
    RuntimeDirectory() {
        const char *previous = getenv("XDG_RUNTIME_DIR");
        if (previous)
            previous_ = previous;
        const char *home = getenv("HOME");
        const std::filesystem::path base =
            previous_ && !previous_->empty() ? previous_->c_str() : (home && *home ? home : "/tmp");
        auto pattern = (base / "ipc-XXXXXX").string();
        REQUIRE(mkdtemp(pattern.data()));
        path_ = pattern;
        REQUIRE(setenv("XDG_RUNTIME_DIR", path_.c_str(), 1) == 0);
    }

    ~RuntimeDirectory() {
        if (previous_)
            setenv("XDG_RUNTIME_DIR", previous_->c_str(), 1);
        else
            unsetenv("XDG_RUNTIME_DIR");
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

  private:
    std::optional<std::string> previous_;
    std::string path_;
};

class RunningServer {
  public:
    RunningServer(Server &server, const Server::Handler &handle,
                  const Server::Disconnected &disconnected = {})
        : server_(server),
          thread_([&server, handle, disconnected] { server.run(handle, disconnected); }) {}

    ~RunningServer() {
        server_.stop();
        thread_.join();
    }

  private:
    Server &server_;
    std::thread thread_;
};

} /* namespace */

TEST_CASE("IPC drops duplicate IDs without interrupting another client", "[ipc]") {
    RuntimeDirectory directory;
    Server server;
    std::atomic<ConnectionId> disconnected{0};
    RunningServer running(
        server,
        [&](ConnectionId connection, const Message &message) {
            server.post(connection, {Type::Pong, message.request_id});
        },
        [&](ConnectionId connection) { disconnected.store(connection); });
    Client first;
    Client second;
    first.connect(2s);
    second.connect(2s);
    first.send({Type::Ping, 1}, 2s);
    CHECK(first.receive(2s).type == Type::Pong);
    first.send({Type::Ping, 1}, 2s);
    CHECK_THROWS_AS(first.receive(2s), Error);
    second.send({Type::Ping, 1}, 2s);
    CHECK(second.receive(2s).type == Type::Pong);
    REQUIRE(disconnected.load() != 0);
    CHECK_FALSE(server.post(disconnected.load(), {Type::Pong, 1}));
}

TEST_CASE("IPC isolates connection output overflow and rejects a second listener", "[ipc]") {
    RuntimeDirectory directory;
    Server server;
    CHECK_THROWS_AS(Server{}, Error);
    RunningServer running(server, [&](ConnectionId connection, const Message &message) {
        if (message.type == Type::Ping) {
            server.post(connection, {Type::Pong, message.request_id});
            return;
        }
        const Message chunk{
            Type::AssistantChunk, message.request_id, {{"text", std::string(220 * 1024, 'x')}}};
        for (int attempt = 0; attempt < 6; ++attempt)
            server.post(connection, chunk);
    });
    Client slow;
    Client control;
    slow.connect(2s);
    control.connect(2s);
    slow.send({Type::Ask, 1, {{"text", "hello"}}}, 2s);
    control.send({Type::Ping, 1}, 2s);
    CHECK(control.receive(2s).type == Type::Pong);
    CHECK_THROWS_AS(slow.receive(2s), Error);
}

TEST_CASE("IPC rejection drains prior events and exactly one error before closing", "[ipc]") {
    RuntimeDirectory directory;
    Server server;
    std::atomic<int> handled{0};
    std::atomic<bool> rejected{false};
    std::atomic<bool> repeated{false};
    std::atomic<bool> posted_late{false};
    RunningServer running(server, [&](ConnectionId connection, const Message &message) {
        ++handled;
        if (message.type == Type::Ping) {
            server.post(connection, {Type::Pong, message.request_id});
            return;
        }
        const Message error{Type::Error, message.request_id, {{"code", "unknown_target"}}};
        rejected = server.reject(connection, error);
        repeated = server.reject(connection, error);
        posted_late = server.post(connection, {Type::Completed, message.request_id});
    });
    Client client;
    client.connect(2s);
    const auto frames =
        encode({Type::Ping, 1}) + encode({Type::Cancel, 9}) + encode({Type::Status, 2});
    REQUIRE(::send(client.descriptor(), frames.data(), frames.size(), MSG_NOSIGNAL) ==
            static_cast<ssize_t>(frames.size()));
    CHECK(client.receive(2s).type == Type::Pong);
    const auto error = client.receive(2s);
    CHECK(error.type == Type::Error);
    CHECK(error.request_id == 9);
    CHECK(error.payload.at("code") == "unknown_target");
    try {
        (void)client.receive(2s);
        FAIL("connection remained open after rejection");
    } catch (const Error &failure) {
        CHECK(failure.code == ErrorCode::disconnected);
    }
    CHECK(rejected.load());
    CHECK_FALSE(repeated.load());
    CHECK_FALSE(posted_late.load());
    CHECK(handled.load() == 2);
}
