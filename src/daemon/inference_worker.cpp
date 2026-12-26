#include "octopus/daemon/inference_worker.hpp"

#include "inference_protocol.hpp"

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace octopus::daemon {
namespace {

namespace wire = inference_protocol;
using namespace std::chrono_literals;

class FileDescriptor {
  public:
    explicit FileDescriptor(int fd = -1) : fd_(fd) {}

    ~FileDescriptor() { reset(); }

    FileDescriptor(const FileDescriptor &) = delete;
    FileDescriptor &operator=(const FileDescriptor &) = delete;

    int get() const noexcept { return fd_; }

    int release() noexcept { return std::exchange(fd_, -1); }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0) {
            close(fd_);
        }
        fd_ = fd;
    }

  private:
    int fd_;
};

bool absolutePath(const std::string &path) {
    return !path.empty() && path.front() == '/' && path.find('\0') == std::string::npos;
}

bool cancelled(const llm::CancellationToken *token) {
    return token != nullptr && token->isCancellationRequested();
}

bool spawn(const std::string &executable, int source, pid_t &pid) {
#if defined(OCTOPUS_HAS_SPAWN_CLOSEFROM)
    posix_spawn_file_actions_t actions;
    if (posix_spawn_file_actions_init(&actions) != 0) {
        return false;
    }
    posix_spawnattr_t attributes;
    if (posix_spawnattr_init(&attributes) != 0) {
        posix_spawn_file_actions_destroy(&actions);
        return false;
    }

    sigset_t empty, defaults;
    sigemptyset(&empty);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGINT);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGHUP);
    sigaddset(&defaults, SIGPIPE);

    char internal[] = "--internal-inference-worker";
    char *const args[] = {const_cast<char *>(executable.c_str()), internal, nullptr};
    char locale[] = "LC_ALL=C";
    char path[] = "PATH=/usr/bin:/bin";
    char *const environment[] = {locale, path, nullptr};

    const auto ok =
        posix_spawn_file_actions_adddup2(&actions, source, wire::channel_fd) == 0 &&
        posix_spawn_file_actions_addclosefrom_np(&actions, wire::channel_fd + 1) == 0 &&
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 &&
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
        posix_spawn_file_actions_adddup2(&actions, STDOUT_FILENO, STDERR_FILENO) == 0 &&
        posix_spawnattr_setsigmask(&attributes, &empty) == 0 &&
        posix_spawnattr_setsigdefault(&attributes, &defaults) == 0 &&
        posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF) ==
            0 &&
        posix_spawn(&pid, executable.c_str(), &actions, &attributes, args, environment) == 0;

    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    return ok;
#else
    static_cast<void>(executable);
    static_cast<void>(source);
    static_cast<void>(pid);
    return false;
#endif
}

bool validReadyDevice(const std::string &device) { return device == "cpu" || device == "vulkan"; }

std::string publicReadinessReason(const std::string &reason) {
    for (const char *allowed : {"model_missing", "model_load_failed", "invalid_template",
                                "health_check_failed", "device_failed", "worker_timeout"}) {
        if (reason == allowed) {
            return reason;
        }
    }
    return "worker_failed";
}

} /* namespace */

struct InferenceWorker::Impl {
    std::string executable;
    std::string model_path;
    int gpu_layers;
    InferenceWorkerDeadlines deadlines;

    FileDescriptor channel;
    pid_t pid = -1;
    std::uint64_t last_id = 0;
    std::string device;
    const llm::CancellationToken *turn_cancellation = nullptr;

    Impl(std::string executable_path, std::string model, int gpu, InferenceWorkerDeadlines timeouts)
        : executable(std::move(executable_path)), model_path(std::move(model)), gpu_layers(gpu),
          deadlines(timeouts) {}

    bool reaped() noexcept {
        if (pid < 0) {
            return true;
        }
        const auto waited = waitpid(pid, nullptr, WNOHANG);
        if (waited != pid && !(waited < 0 && errno == ECHILD))
            return false;

        pid = -1;
        channel.reset();
        return true;
    }

    bool awaitExit(std::chrono::milliseconds duration) noexcept {
        const auto deadline = wire::Clock::now() + duration;
        while (!reaped()) {
            if (wire::Clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(10ms);
        }
        return true;
    }

    void stop(std::chrono::milliseconds grace) noexcept {
        channel.reset();
        device.clear();
        if (awaitExit(grace))
            return;

        kill(pid, SIGTERM);
        if (awaitExit(250ms))
            return;

        kill(pid, SIGKILL);
        awaitExit(250ms);
    }

    bool alive() noexcept { return !reaped() && channel.get() >= 0; }

    bool open() {
        if (!reaped()) {
            return false;
        }
        /**
         * The private inference channel is a socketpair. Both ends are already
         * connected when created, with no listener or socket pathname. Keep one
         * end in the daemon and map the other to wire::channel_fd during spawn.
         */
        int descriptors[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, descriptors) != 0) {
            return false;
        }
        FileDescriptor parent(descriptors[0]);
        FileDescriptor child(descriptors[1]);
        /* The source must differ from the target even with inherited stdin closed. */
        const FileDescriptor source(fcntl(child.get(), F_DUPFD_CLOEXEC, wire::channel_fd + 1));
        if (source.get() < 0 || !spawn(executable, source.get(), pid)) {
            return false;
        }
        channel.reset(parent.release());
        last_id = 0;
        return true;
    }

    /**
     * Private messages are MessagePack. In JSON notation, the first transaction
     * can send {"id":1,"operation":"start","model_path":"/models/qwen.gguf",
     * "gpu_layers":99} and receive {"device":"vulkan","id":1}.
     */
    wire::Json transact(wire::Json request, wire::Clock::time_point deadline,
                        const llm::CancellationToken *cancellation) {
        if (!alive() || cancelled(cancellation)) {
            return {};
        }
        const auto id = ++last_id;
        request["id"] = id;
        const auto sent = wire::writeMessage(channel.get(), request, deadline, cancellation);
        if (sent == wire::WriteResult::TooLarge) {
            return {{"reason", "worker_message_too_large"}};
        }
        if (sent == wire::WriteResult::Sent) {
            auto reply = wire::readMessage(channel.get(), deadline, false, cancellation,
                                           deadlines.cancellation);
            if (reply && reply->contains("id") && reply->at("id").is_number_unsigned() &&
                reply->at("id").get<std::uint64_t>() == id) {
                return std::move(*reply);
            }
        }
        const bool timed_out = wire::Clock::now() >= deadline;
        stop(0ms);
        return timed_out ? wire::Json{{"reason", "worker_timeout"}} : wire::Json{};
    }

    WorkerReadiness start(const llm::CancellationToken *cancellation) {
        if (alive() && !device.empty()) {
            return {true, device, {}};
        }
        if (!absolutePath(executable) || !absolutePath(model_path) || gpu_layers < 0) {
            return {false, {}, "invalid_worker_configuration"};
        }

        const auto deadline = wire::Clock::now() + deadlines.startup;
        int layers = gpu_layers;
        for (;;) {
            if (cancelled(cancellation)) {
                return {false, {}, "cancelled"};
            }
            if (!open()) {
                return {false, {}, "worker_start_failed"};
            }

            /**
             * start carries model_path and gpu_layers. The child returns device on success,
             * or a reason such as {"id":1,"reason":"model_missing"} on failure.
             */
            const auto response = transact(
                {{"operation", "start"}, {"model_path", model_path}, {"gpu_layers", layers}},
                deadline, cancellation);
            if (cancelled(cancellation)) {
                stop(0ms);
                return {false, {}, "cancelled"};
            }
            if (response.is_object() && response.contains("device") &&
                response.at("device").is_string()) {
                device = response.at("device").get<std::string>();
                if (validReadyDevice(device)) {
                    return {true, device, {}};
                }
            }

            const auto reason =
                response.is_object() && response.contains("reason") &&
                        response.at("reason").is_string()
                    ? publicReadinessReason(response.at("reason").get<std::string>())
                    : "worker_failed";
            stop(0ms);
            if (reason != std::string_view("device_failed") || layers == 0 ||
                wire::Clock::now() >= deadline) {
                return {false, {}, reason};
            }
            layers = 0;
        }
    }
};

InferenceWorker::InferenceWorker(std::string executable, std::string absolute_model_path,
                                 int gpu_layers, InferenceWorkerDeadlines deadlines)
    : impl_(std::make_unique<Impl>(std::move(executable), std::move(absolute_model_path),
                                   gpu_layers, deadlines)) {}

InferenceWorker::~InferenceWorker() { stop(); }

WorkerReadiness InferenceWorker::start(const llm::CancellationToken *cancellation) {
    return impl_->start(cancellation);
}

bool InferenceWorker::alive() { return impl_->alive(); }

void InferenceWorker::stop() noexcept { impl_->stop(impl_->deadlines.shutdown); }

void InferenceWorker::setTurnCancellation(const llm::CancellationToken *cancellation) noexcept {
    impl_->turn_cancellation = cancellation;
}

/**
 * Example render request, in JSON notation before MessagePack encoding:
 * {"id":2,"operation":"render","input":{"messages":[{"role":"user",
 * "content":"Hello","calls":[],"call_id":""}],"tools":[],
 * "add_generation_prompt":true,"reasoning":0}}
 * The reply carries {"id":2,"text":"rendered prompt"} or a reason.
 */
llm::TemplateRenderResult InferenceWorker::render(const llm::ChatTemplateRequest &request) const {
    const auto response =
        impl_->transact({{"operation", "render"}, {"input", wire::encode(request)}},
                        wire::Clock::now() + impl_->deadlines.operation, impl_->turn_cancellation);
    if (cancelled(impl_->turn_cancellation)) {
        return llm::TemplateRenderResult::failure("inference cancelled");
    }
    if (!response.is_object() || !response.contains("text") || !response.at("text").is_string())
        return llm::TemplateRenderResult::failure("inference worker could not render the prompt");
    return llm::TemplateRenderResult::success(response.at("text").get<std::string>());
}

/**
 * Example generate request, shown without the remaining sampler options:
 * {"id":3,"operation":"generate","input":{"prompt":"rendered prompt",
 * "stops":[],"max_tokens":64}}.
 * The reply is {"id":3,"text":"Hello!","finish":0,"tokens":2} or a reason.
 * The finish field is a numeric FinishReason. Zero means Stop.
 */
llm::InferenceResult InferenceWorker::generate(const llm::CompiledPrompt &prompt,
                                               const llm::GenerationOptions &options,
                                               const llm::CancellationToken *cancellation,
                                               llm::CompletionSink *) {
    const auto validation = llm::validateGenerationOptions(options);
    if (!validation.ok) {
        return llm::InferenceResult::failure(validation.error);
    }
    const auto response =
        impl_->transact({{"operation", "generate"}, {"input", wire::encode(prompt, options)}},
                        wire::Clock::now() + impl_->deadlines.operation, cancellation);
    if (cancelled(cancellation)) {
        return llm::InferenceResult::success({{}, llm::FinishReason::Cancelled, 0});
    }
    constexpr auto failure = "inference worker could not generate a completion";
    try {
        if (!response.is_object())
            return llm::InferenceResult::failure(failure);
        if (!response.contains("text")) {
            if (response.value("reason", "") == std::string_view("device_failed"))
                impl_->stop(0ms);
            return llm::InferenceResult::failure(failure);
        }

        const auto finish = response.at("finish").get<llm::FinishReason>();
        const auto tokens = response.at("tokens").get<int>();
        if (finish < llm::FinishReason::Stop || finish > llm::FinishReason::Cancelled ||
            tokens < 0 || tokens > options.max_tokens) {
            impl_->stop(0ms);
            return llm::InferenceResult::failure("invalid inference worker completion");
        }
        if (finish == llm::FinishReason::Cancelled)
            return llm::InferenceResult::success({{}, finish, tokens});
        return llm::InferenceResult::success(
            {response.at("text").get<std::string>(), finish, tokens});
    } catch (const wire::Json::exception &) {
        impl_->stop(0ms);
        return llm::InferenceResult::failure(failure);
    }
}

} /* namespace octopus::daemon */
