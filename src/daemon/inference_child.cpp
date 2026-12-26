#include "inference_protocol.hpp"
#include "octopus/daemon/inference_worker.hpp"
#include "octopus/inference/backend/llama_cpp_backend.hpp"

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace octopus::daemon {
namespace {

namespace wire = inference_protocol;
constexpr auto fd = wire::channel_fd;
constexpr auto child_deadline = wire::Clock::time_point::max();

bool validPrivateChannel() {
    sockaddr_storage address{};
    socklen_t address_size = sizeof(address);
    int type = 0;
    socklen_t type_size = sizeof(type);
    ucred credentials{};
    socklen_t credentials_size = sizeof(credentials);
    return prctl(PR_SET_PDEATHSIG, SIGKILL) == 0 &&
           getpeername(fd, reinterpret_cast<sockaddr *>(&address), &address_size) == 0 &&
           address.ss_family == AF_UNIX &&
           getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_size) == 0 && type == SOCK_STREAM &&
           getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &credentials_size) == 0 &&
           credentials_size == sizeof(credentials) && credentials.uid == geteuid() &&
           credentials.pid == getppid() && credentials.pid > 1 &&
           fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

class ChannelCancellation final : public llm::CancellationToken {
  public:
    bool isCancellationRequested() const noexcept override {
        if (!cancelled_) {
            unsigned char byte = 0;
            const auto received = recv(fd, &byte, 1, MSG_DONTWAIT);
            cancelled_ =
                received >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
        }
        return cancelled_;
    }

  private:
    mutable bool cancelled_ = false;
};

std::string probe(inference::LlamaCppBackend &backend) {
    if (!backend.modelLoaded()) {
        return "model_load_failed";
    }
    const auto rendered =
        backend.render({{{"user", "Hello"}}, true, llm::TemplateReasoningPolicy::Disabled, {}});
    if (!rendered || rendered.value().empty()) {
        return "invalid_template";
    }

    llm::GenerationOptions options;
    options.max_tokens = 1;
    const ChannelCancellation cancellation;
    const auto completion =
        backend.generate({rendered.value(), {}}, options, &cancellation, nullptr);
    if (!completion) {
        return backend.usesGpu() ? "device_failed" : "health_check_failed";
    }
    if (completion.value().finish_reason == llm::FinishReason::Cancelled) {
        return "health_check_failed";
    }
    return {};
}

std::string initialize(const wire::Json &message,
                       std::unique_ptr<inference::LlamaCppBackend> &backend) {
    const auto path = message.at("model_path").get<std::string>();
    const auto gpu_layers = message.at("gpu_layers").get<int>();
    struct stat metadata{};
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos ||
        stat(path.c_str(), &metadata) != 0 || !S_ISREG(metadata.st_mode)) {
        return "model_missing";
    }
    backend = std::make_unique<inference::LlamaCppBackend>(
        inference::LlamaCppBackendOptions{path, gpu_layers, true});
    return probe(*backend);
}

wire::Json execute(inference::LlamaCppBackend &backend, const wire::Json &message) {
    const auto &operation = message.at("operation");
    const auto &input = message.at("input");
    if (operation == "render") {
        auto result = backend.render(wire::decodeTemplate(input));
        if (result) {
            return {{"text", std::move(result.value())}};
        }
        return {{"reason", "render_failed"}};
    }
    if (operation == "generate") {
        const ChannelCancellation cancellation;
        const auto options = wire::decodeOptions(input);
        auto result = backend.generate(wire::decodePrompt(input), options, &cancellation, nullptr);
        if (result) {
            auto &value = result.value();
            if (value.finish_reason == llm::FinishReason::Cancelled) {
                value.text.clear();
            }
            return {{"text", std::move(value.text)},
                    {"finish", value.finish_reason},
                    {"tokens", value.generated_tokens}};
        }
        return {{"reason", result.failureKind() == llm::FailureKind::BackendUnavailable
                               ? "device_failed"
                               : "generation_failed"}};
    }
    return {{"reason", "unknown_operation"}};
}

int serve() {
    /**
     * Parent sends {"id":1,"operation":"start","model_path":"/models/qwen.gguf",
     * "gpu_layers":99}. After the readiness probe, the child responds with
     * {"device":"vulkan","id":1} or {"id":1,"reason":"model_missing"}.
     * These objects are shown as JSON. The wire format is MessagePack.
     */
    const auto init = wire::readMessage(fd, child_deadline);
    if (!init || init->at("operation") != "start") {
        return 1;
    }
    auto last_id = init->at("id").get<std::uint64_t>();
    std::unique_ptr<inference::LlamaCppBackend> backend;
    const auto reason = initialize(*init, backend);
    if (!reason.empty()) {
        wire::writeMessage(fd, {{"id", last_id}, {"reason", reason}}, child_deadline);
        return 0;
    }

    if (wire::writeMessage(fd, {{"id", last_id}, {"device", backend->usesGpu() ? "vulkan" : "cpu"}},
                           child_deadline) != wire::WriteResult::Sent) {
        return 1;
    }

    /**
     * After startup, render returns {"id":2,"text":"rendered prompt"}. Generate
     * returns {"id":3,"text":"Hello!","finish":0,"tokens":2}. On failure the
     * reply carries a reason, such as {"id":3,"reason":"generation_failed"}.
     */
    while (const auto message = wire::readMessage(fd, child_deadline, true)) {
        const auto id = message->at("id").get<std::uint64_t>();
        if (id <= last_id) {
            return 1;
        }
        last_id = id;
        auto response = execute(*backend, *message);
        response["id"] = id;
        auto sent = wire::writeMessage(fd, response, child_deadline);
        if (sent == wire::WriteResult::TooLarge) {
            sent = wire::writeMessage(fd, {{"id", id}, {"reason", "worker_message_too_large"}},
                                      child_deadline);
        }
        if (sent != wire::WriteResult::Sent) {
            return 1;
        }
    }
    return 0;
}

} /* namespace */

int runInferenceWorker() {
    /**
     * The startup flag selects this entry point. Verify that the inherited
     * socket belongs to the parent process and the same user before reading
     * the startup message and loading the model.
     */
    if (!validPrivateChannel()) {
        return 1;
    }
    try {
        return serve();
    } catch (const std::exception &) {
        return 1;
    }
}

} /* namespace octopus::daemon */
