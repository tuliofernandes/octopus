#include "daemon/inference_protocol.hpp"
#include "octopus/daemon/inference_worker.hpp"

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

using namespace std::chrono_literals;
using octopus::daemon::InferenceWorker;
namespace wire = octopus::daemon::inference_protocol;
constexpr octopus::daemon::InferenceWorkerDeadlines deadlines{500ms, 500ms, 100ms, 100ms};

int fakeChild() {
    const int fd = wire::channel_fd;
    const auto io_deadline = wire::Clock::time_point::max();
    const auto init = wire::readMessage(fd, io_deadline);
    if (!init || init->at("operation") != "start") {
        return 1;
    }
    if (init->at("model_path") == "/never-ready") {
        for (;;) {
            pause();
        }
    }
    if (init->at("model_path") == "/broken-template") {
        wire::writeMessage(fd, {{"id", init->at("id")}, {"reason", "invalid_template"}},
                           io_deadline);
        return 0;
    }
    if (init->at("model_path") == "/bad-device" && init->at("gpu_layers") != 0) {
        wire::writeMessage(fd, {{"id", init->at("id")}, {"reason", "device_failed"}}, io_deadline);
        return 0;
    }
    constexpr int sentinel_fd = 42;
    const bool clean_fds = fcntl(sentinel_fd, F_GETFD) == -1 && errno == EBADF;
    wire::writeMessage(fd, {{"id", init->at("id")}, {"device", "cpu"}, {"clean_fds", clean_fds}},
                       io_deadline);
    while (const auto request = wire::readMessage(fd, io_deadline, true)) {
        const auto id = request->at("id");
        const auto operation = request->at("operation");
        if (operation == "render") {
            const auto input = wire::decodeTemplate(request->at("input"));
            std::string result = std::to_string(getpid()) + (clean_fds ? ":" : "leaked:");
            if (!input.tools.empty()) {
                result += input.tools.front().description;
            }
            for (const auto &message : input.messages) {
                result += message.content;
            }
            wire::writeMessage(fd, {{"id", id}, {"text", result}}, io_deadline);
        } else {
            const auto prompt = wire::decodePrompt(request->at("input"));
            if (prompt.text == "deep reply") {
                wire::Json text = "finished";
                for (int level = 0; level < 80; ++level) {
                    text = wire::Json::array({std::move(text)});
                }
                wire::writeMessage(fd, {{"id", id}, {"extra", std::move(text)}}, io_deadline);
                continue;
            }
            if (prompt.text == "die") {
                return 1;
            }
            if (prompt.text == "cancel") {
                unsigned char cancel = 0;
                while (recv(fd, &cancel, 1, MSG_DONTWAIT) == -1 &&
                       (errno == EAGAIN || errno == EINTR)) {
                    std::this_thread::sleep_for(2ms);
                }
                if (cancel != wire::cancel_byte) {
                    return 1;
                }
            }
            const auto reason = prompt.text == "cancel" ? octopus::llm::FinishReason::Cancelled
                                                        : octopus::llm::FinishReason::Stop;
            wire::writeMessage(
                fd, {{"id", id}, {"text", "done"}, {"finish", reason}, {"tokens", 1}}, io_deadline);
        }
    }
    return 0;
}

class TimedCancellation final : public octopus::llm::CancellationToken {
  public:
    explicit TimedCancellation(wire::Clock::duration delay) : when_(wire::Clock::now() + delay) {}

    bool isCancellationRequested() const noexcept override { return wire::Clock::now() >= when_; }

  private:
    wire::Clock::time_point when_;
};

} /* namespace */

TEST_CASE("Inference worker retains one child and transports large owned requests", "[worker]") {
    const auto extra = open("/dev/null", O_RDONLY | O_CLOEXEC);
    REQUIRE(extra >= 0);
    if (extra != 42) {
        REQUIRE(dup2(extra, 42) == 42);
        close(extra);
    }
    InferenceWorker worker("/proc/self/exe", "/test-model", 99, deadlines);
    const auto status = worker.start();
    close(42);
    REQUIRE(status.ready);
    CHECK(status.device == "cpu");
    const std::string history(330000, 'H');
    const std::string catalog(330000, 'T');
    const octopus::llm::ChatTemplateRequest request{
        {{"user", history}}, true, {}, {{"test", "fake", catalog, {}, {}, {}}}};
    const auto first = worker.render(request);
    REQUIRE(first);
    const auto separator = first.value().find(':');
    REQUIRE(separator != std::string::npos);
    CHECK(first.value().substr(separator + 1) == catalog + history);
    const auto second = worker.render(request);
    REQUIRE(second);
    CHECK(first.value() == second.value());
}

TEST_CASE("Inference worker cancels without publishing partial text and renews after death",
          "[worker]") {
    InferenceWorker worker("/proc/self/exe", "/test-model", 99, deadlines);
    REQUIRE(worker.start().ready);
    const auto old = worker.render({});
    REQUIRE(old);
    const TimedCancellation cancel(30ms);
    const auto result = worker.generate({"cancel", {}}, {}, &cancel, nullptr);
    REQUIRE(result);
    CHECK(result.value().finish_reason == octopus::llm::FinishReason::Cancelled);
    CHECK(result.value().text.empty());
    CHECK(worker.alive());
    CHECK_FALSE(worker.generate({"die", {}}, {}, nullptr, nullptr));
    CHECK_FALSE(worker.alive());
    REQUIRE(worker.start().ready);
    const auto replacement = worker.render({});
    REQUIRE(replacement);
    CHECK(old.value() != replacement.value());
}

TEST_CASE("Inference readiness reports stable startup failures and bounds cancellation",
          "[worker]") {
    InferenceWorker invalid("/proc/self/exe", "/broken-template", 99, deadlines);
    CHECK(invalid.start().reason == "invalid_template");
    CHECK_FALSE(invalid.alive());

    InferenceWorker stalled("/proc/self/exe", "/never-ready", 99, deadlines);
    const TimedCancellation cancel(30ms);
    const auto before = wire::Clock::now();
    CHECK(stalled.start(&cancel).reason == "cancelled");
    CHECK(wire::Clock::now() - before < 400ms);
    CHECK_FALSE(stalled.alive());
}

TEST_CASE("Inference readiness falls back to a new CPU process and reports a startup timeout",
          "[worker]") {
    InferenceWorker fallback("/proc/self/exe", "/bad-device", 99, deadlines);
    const auto recovered = fallback.start();
    REQUIRE(recovered.ready);
    CHECK(recovered.device == "cpu");

    InferenceWorker stalled("/proc/self/exe", "/never-ready", 99, deadlines);
    CHECK(stalled.start().reason == "worker_timeout");
    CHECK_FALSE(stalled.alive());
}

TEST_CASE("Inference worker rejects structurally excessive replies and disconnects", "[worker]") {
    InferenceWorker worker("/proc/self/exe", "/test-model", 99, deadlines);
    REQUIRE(worker.start().ready);
    CHECK_FALSE(worker.generate({"deep reply", {}}, {}, nullptr, nullptr));
    CHECK_FALSE(worker.alive());
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--internal-inference-worker") {
        return fakeChild();
    }
    return Catch::Session().run(argc, argv);
}
