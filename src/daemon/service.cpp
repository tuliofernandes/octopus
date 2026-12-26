#include "octopus/daemon/service.hpp"

#include "octopus/chat/request.hpp"
#include "octopus/chat/runtime.hpp"
#include "octopus/daemon/resume_monitor.hpp"
#include "octopus/infra/os/process.hpp"
#include "octopus/ipc/server.hpp"
#include "octopus/llm/context.hpp"
#include "octopus/tool/resources.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace octopus::daemon {

namespace {

using ipc::ConnectionId;
using ipc::Message;
using ipc::Type;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using tool::ApprovalDecision;

constexpr auto approval_timeout = 120s;
constexpr std::size_t max_response = 128 * 1024;
constexpr std::size_t response_fragment = 32 * 1024;
constexpr std::size_t session_history = 8 * 1024 * 1024;
constexpr std::size_t total_history = 64 * 1024 * 1024;

class Cancellation final : public llm::CancellationToken {
  public:
    Cancellation() = default;

    Cancellation(ResumeStamp stamp, ResumeClock clock)
        : resume_stamp_(stamp), resume_clock_(clock) {}

    bool isCancellationRequested() const noexcept override {
        if (cancelled_.load())
            return true;
        if (!resume_clock_)
            return false;
        const auto state = compareResumeSamples(resume_stamp_, resume_clock_());
        if (state == ResumeState::Resumed ||
            (approval_started_.load() && state == ResumeState::Unobservable)) {
            cancelled_.store(true);
            return true;
        }
        return false;
    }

    /* The same token guards the reply, policy return and final process spawn. */
    bool beginApproval() noexcept {
        approval_started_.store(true);
        return !isCancellationRequested();
    }

    void cancel() noexcept { cancelled_.store(true); }

  private:
    mutable std::atomic<bool> cancelled_{false};
    std::atomic<bool> approval_started_{false};
    const ResumeStamp resume_stamp_;
    const ResumeClock resume_clock_ = nullptr;
};

class Signals {
  public:
    Signals() {
        sigset_t mask;
        sigemptyset(&mask);
        for (int signal : {SIGINT, SIGTERM, SIGHUP, SIGPIPE})
            sigaddset(&mask, signal);
        if (pthread_sigmask(SIG_BLOCK, &mask, &previous_) != 0)
            throw std::runtime_error("signal mask failed");
        descriptor = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
        if (descriptor < 0) {
            pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
            throw std::runtime_error("signal channel failed");
        }
    }

    ~Signals() {
        close(descriptor);
        pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
    }

    Signals(const Signals &) = delete;
    Signals &operator=(const Signals &) = delete;
    int descriptor;

  private:
    sigset_t previous_;
};

/* All callers supply constant messages or allowlisted state fields. */
void logEvent(int stream, std::string_view message) {
    struct stat status{};
    if (fstat(stream, &status) != 0)
        return;
    if (S_ISFIFO(status.st_mode) || S_ISCHR(status.st_mode)) {
        const auto path = "/proc/self/fd/" + std::to_string(stream);
        const int fd = open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
        if (fd < 0)
            return;
        const auto ignored = write(fd, message.data(), message.size());
        (void)ignored;
        close(fd);
        return;
    }
    if (S_ISSOCK(status.st_mode)) {
        const auto ignored =
            send(stream, message.data(), message.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
        (void)ignored;
        return;
    }
    const auto ignored = write(stream, message.data(), message.size());
    (void)ignored;
}

/**
 * An error payload can be {"code":"busy","message":"Another request is in progress.",
 * "recoverable":true}. The caller supplies the request ID for the envelope.
 */
Message error(std::uint64_t id, std::string_view code, std::string_view message,
              bool recoverable = false) {
    return {Type::Error, id, {{"code", code}, {"message", message}, {"recoverable", recoverable}}};
}

void require(bool valid) {
    if (!valid)
        throw ipc::Error(ipc::ErrorCode::protocol, "invalid request payload or state");
}

std::string challenge() {
    std::array<unsigned char, 16> data{};
    if (getrandom(data.data(), data.size(), GRND_NONBLOCK) != static_cast<ssize_t>(data.size()))
        return {};
    constexpr std::string_view digits = "0123456789abcdef";
    std::string key;
    for (auto byte : data) {
        key.push_back(digits[byte >> 4]);
        key.push_back(digits[byte & 15]);
    }
    return key;
}

struct Session;

class Work {
  public:
    Work(ConnectionId connection_id, const Message &message, std::shared_ptr<Session> session,
         ipc::Server &server, ResumeStamp resume_stamp, ResumeClock resume_clock)
        : connection(connection_id), request(message), chat(std::move(session)),
          cancellation(resume_stamp, resume_clock), server_(server) {}

    /**
     * For example, tool_started {"call_id":"call-1","label":"Running pwd"}
     * uses this Work's connection and request ID for delivery.
     */
    bool send(Type type, Json payload) {
        if (server_.post(connection, {type, request.request_id, std::move(payload)}))
            return true;
        cancel();
        return false;
    }

    void cancel() {
        std::lock_guard lock(approval_mutex_);
        cancellation.cancel();
        approval_changed_.notify_all();
    }

    ApprovalDecision approve(const tool::ApprovalRequest &proposal,
                             const infra::os::ExecutionContext &context) {
        if (!cancellation.beginApproval())
            return ApprovalDecision::Cancel;
        if (!context.supported() || !context.matches())
            return ApprovalDecision::Deny;
        const auto key = challenge();
        if (key.empty())
            return ApprovalDecision::Deny;
        /**
         * approval_required payload example, with the original turn request ID:
         * {"challenge":"0123456789abcdef0123456789abcdef","call_id":"call-1",
         * "identity":"os.exec","permissions":["process.exec"],"arguments":{"command":"pwd"},
         * "cwd":"/home/dev/project","timeout_ms":120000}.
         */
        Json payload{{"challenge", key},
                     {"call_id", proposal.call_id},
                     {"identity", proposal.identity},
                     {"permissions", proposal.permissions},
                     {"arguments", proposal.arguments},
                     {"cwd", context.directory()},
                     {"timeout_ms", std::chrono::milliseconds(approval_timeout).count()}};
        try {
            ipc::encode({Type::ApprovalRequired, request.request_id, payload});
        } catch (const ipc::Error &) {
            return ApprovalDecision::Deny;
        }

        std::unique_lock lock(approval_mutex_);
        approval_id_ = key;
        approval_call_ = proposal.call_id;
        approval_decision_.reset();
        expires_ = Clock::now() + approval_timeout;
        if (!server_.post(connection,
                          {Type::ApprovalRequired, request.request_id, std::move(payload)})) {
            cancellation.cancel();
            approval_id_.clear();
            return ApprovalDecision::Cancel;
        }

        /**
         * The executor waits here while the IPC loop remains free to receive
         * the answer or notice a disconnect. The wait releases approval_mutex_
         * so Work::reply() or Work::cancel() can record the decision and wake it.
         */
        approval_changed_.wait_until(lock, expires_, [&] {
            return approval_decision_.has_value() || cancellation.isCancellationRequested();
        });
        approval_id_.clear();
        if (cancellation.isCancellationRequested())
            return ApprovalDecision::Cancel;
        if (Clock::now() >= expires_ || !context.matches())
            return ApprovalDecision::Deny;
        return approval_decision_.value_or(ApprovalDecision::Deny);
    }

    bool reply(const Json &payload) {
        std::lock_guard lock(approval_mutex_);
        if (cancellation.isCancellationRequested() || approval_id_.empty() || approval_decision_ ||
            Clock::now() >= expires_ || payload.at("challenge") != approval_id_ ||
            payload.at("call_id") != approval_call_)
            return false;
        approval_decision_ =
            payload.at("allow").get<bool>() ? ApprovalDecision::Allow : ApprovalDecision::Deny;
        approval_changed_.notify_all();
        return true;
    }

    const ConnectionId connection;
    const Message request;
    std::shared_ptr<Session> chat;
    Cancellation cancellation;
    bool answer_committed = false;
    std::vector<Message> response_chunks;

  private:
    ipc::Server &server_;
    std::mutex approval_mutex_;
    std::condition_variable approval_changed_;
    std::string approval_id_;
    std::string approval_call_;
    std::optional<ApprovalDecision> approval_decision_;
    Clock::time_point expires_;
};

class SessionApproval final : public tool::ApprovalRequester {
  public:
    explicit SessionApproval(const infra::os::ExecutionContext &context) : context_(context) {}

    ApprovalDecision request(const tool::ApprovalRequest &proposal,
                             const core::CancellationToken *token) const override {
        if (token && token->isCancellationRequested())
            return ApprovalDecision::Cancel;
        return work ? work->approve(proposal, context_) : ApprovalDecision::Deny;
    }

    Work *work = nullptr;

  private:
    const infra::os::ExecutionContext &context_;
};

struct Session {
    Session(llm::Runtime &llm, std::shared_ptr<const infra::os::ExecutionContext> execution_context,
            const tool::TrustedToolRoot &tools, std::atomic<std::size_t> &total, bool debug_tools)
        : context(std::move(execution_context)), approval(*context), policy(approval),
          executor(registry, policy),
          runtime(llm, registry, executor,
                  chat::makeConversationRequest(chat::conversationGeneration(), {},
                                                chat::hostOperatingSystem())),
          debug(debug_tools), total_(total) {
        tool::loadTools(registry, tools, context);
    }

    ~Session() { total_.fetch_sub(accounted_); }

    std::size_t historyLimit() const {
        return std::min(session_history, total_history - total_.load() + accounted_);
    }

    void accountHistory() {
        const auto size = runtime.historyBytes();
        total_.fetch_add(size);
        total_.fetch_sub(accounted_);
        accounted_ = size;
    }

    std::shared_ptr<const infra::os::ExecutionContext> context;
    tool::Registry registry;
    SessionApproval approval;
    tool::CapabilitySecurityPolicy policy;
    tool::Executor executor;
    chat::Runtime runtime;
    const bool debug;

  private:
    std::atomic<std::size_t> &total_;
    std::size_t accounted_ = 0;
};

std::string validUtf8(std::string_view text) {
    return Json::parse(Json(text).dump(-1, ' ', false, Json::error_handler_t::replace))
        .get<std::string>();
}

/**
 * Example payloads on the same turn, correlated by call_id:
 * tool_started  {"call_id":"call-1","label":"Running pwd"}
 * tool_detail   {"call_id":"call-1","stream":"stdout","text":"/home/dev/project\n"}
 * tool_finished {"call_id":"call-1","failed":false,"cancelled":false,"duration_ms":2.5}.
 */
class Activity final : public tool::ActivityObserver {
  public:
    explicit Activity(Work &work) : work_(work) {}

    void started(const tool::ActivityStart &event) override {
        work_.send(Type::ToolStarted,
                   {{"call_id", event.call_id},
                    {"label", event.descriptor.action + " " + validUtf8(event.descriptor.target)}});
    }

    void updated(const tool::ActivityStart &event, const tool::ActivityDetail &detail) override {
        work_.send(Type::ToolDetail, {{"call_id", event.call_id},
                                      {"stream", detail.stream},
                                      {"text", validUtf8(detail.text)}});
    }

    void finished(const tool::ActivityStart &event, const tool::Result &result) override {
        const bool failed =
            result.status != tool::Status::Success && result.status != tool::Status::Cancelled;
        Json payload{{"call_id", event.call_id},
                     {"failed", failed},
                     {"cancelled", result.status == tool::Status::Cancelled}};
        if (result.duration)
            payload["duration_ms"] =
                std::chrono::duration<double, std::milli>(*result.duration).count();
        if (result.error)
            payload["message"] = validUtf8(result.error->message);
        if (result.summary && (result.error || event.identity == "web.search"))
            payload["summary"] = validUtf8(*result.summary);
        work_.send(Type::ToolFinished, std::move(payload));
    }

  private:
    Work &work_;
};

/**
 * A short answer yields completed {"text":"Hello!"}. A larger answer yields
 * one or more assistant_chunk {"text":"..."} frames and completed {"text":""}.
 */
Message completed(Work &work, const std::string &response) {
    const auto id = work.request.request_id;
    const auto text = validUtf8(response);
    if (text.size() > max_response)
        return error(id, "response_limit", "Response exceeds the output limit.", true);
    if (text.size() <= response_fragment)
        return {Type::Completed, id, {{"text", text}}};
    for (std::size_t offset = 0; offset < text.size();) {
        auto end = std::min(offset + response_fragment, text.size());
        while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
            --end;
        work.response_chunks.push_back(
            {Type::AssistantChunk, id, {{"text", text.substr(offset, end - offset)}}});
        offset = end;
    }
    return {Type::Completed, id, {{"text", ""}}};
}

/**
 * The calling thread runs public IPC and handles short control requests. A
 * single executor owns backend calls and turns. This lets status, cancellation
 * and approval messages reach the daemon while inference or a tool is running.
 */
class Service {
  public:
    Service(ipc::Server &server, llm::Runtime &runtime, BackendLifecycle backend,
            const std::filesystem::path &tools, ResumeClock resume_clock)
        : server_(server), runtime_(runtime), backend_(std::move(backend)),
          resume_clock_(resume_clock) {
        if (!tools.empty()) {
            try {
                tools_.emplace(tools);
            } catch (const std::runtime_error &) {
                /* Ask and status are independent of the native tool catalog. */
            }
        }
        status_["chat_available"] = tools_.has_value();
    }

    void run(Signals &signals) {
        ResumeMonitor resume([&] { requestRecovery(); });
        std::thread executor([&] { execute(); });
        try {
            server_.run([&](auto id, const auto &message) { handle(id, message); },
                        [&](auto id) { disconnect(id); }, signals.descriptor,
                        [&] {
                            signalfd_siginfo signal{};
                            while (read(signals.descriptor, &signal, sizeof(signal)) ==
                                   sizeof(signal)) {
                                if (signal.ssi_signo == SIGHUP)
                                    logEvent(STDERR_FILENO, "octopusd reload_unsupported\n");
                                else if (signal.ssi_signo == SIGINT || signal.ssi_signo == SIGTERM)
                                    server_.stop();
                            }
                        });
        } catch (...) {
            shutdown();
            executor.join();
            throw;
        }
        shutdown();
        executor.join();
    }

  private:
    struct Connection {
        std::shared_ptr<Session> chat;
        std::uint64_t last_turn = 0;
    };

    void shutdown() {
        std::lock_guard lock(mutex_);
        stopping_.cancel();
        if (active_)
            active_->cancel();
        wakeup_.notify_one();
    }

    /**
     * Losing the connection cancels its active request. Defer destruction
     * of its session to the executor, since unloading native modules can run
     * callbacks that would otherwise block the public IPC loop.
     */
    void disconnect(ConnectionId id) {
        std::lock_guard lock(mutex_);
        if (active_ && active_->connection == id)
            active_->cancel();
        const auto connection = connections_.find(id);
        if (connection != connections_.end()) {
            if (connection->second.chat)
                retired_.push_back(std::move(connection->second.chat));
            connections_.erase(connection);
        }
        wakeup_.notify_one();
    }

    bool ownsActiveWork(ConnectionId id, std::uint64_t request) const {
        return active_ && active_->connection == id && active_->request.request_id == request;
    }

    /**
     * cancel {} carries the target turn's request ID. An unmatched ID yields
     * error {"code":"unknown_request","message":"Unknown cancellation target.",
     * "recoverable":false} before the server closes that connection.
     */
    void cancelWorkLocked(ConnectionId id, const Message &message) {
        require(message.payload.empty());
        const auto number = message.request_id;
        if (ownsActiveWork(id, number)) {
            active_->cancel();
            return;
        }

        const auto connection = connections_.find(id);
        if (connection != connections_.end() && number == connection->second.last_turn)
            return;
        server_.reject(id, error(number, "unknown_request", "Unknown cancellation target."));
    }

    /**
     * approval_reply {"call_id":"call-1","allow":true,
     * "challenge":"0123456789abcdef0123456789abcdef"} reuses the turn request ID.
     * A rejected reply produces error with code "invalid_approval".
     */
    void replyToApprovalLocked(ConnectionId id, const Message &message) {
        const auto number = message.request_id;
        const auto &payload = message.payload;
        const bool owned = ownsActiveWork(id, number);
        const bool valid = payload.size() == 3 && payload.contains("challenge") &&
                           payload["challenge"].is_string() && payload.contains("call_id") &&
                           payload["call_id"].is_string() && payload.contains("allow") &&
                           payload["allow"].is_boolean();
        if (owned && valid && active_->reply(payload))
            return;
        if (owned)
            active_->cancel();
        server_.reject(id, error(number, "invalid_approval", "Invalid approval reply."));
    }

    /**
     * ping {} returns pong {}. status {} returns completed with a snapshot such
     * as {"state":"ready","profile":"qwen35","device":"cpu","epoch":2,"chat_available":true}.
     */
    void handle(ConnectionId id, const Message &message) {
        std::lock_guard lock(mutex_);
        checkResumeLocked();
        switch (message.type) {
        case Type::Ping:
            require(message.payload.empty());
            server_.post(id, {Type::Pong, message.request_id});
            return;
        case Type::Status:
            require(message.payload.empty());
            server_.post(id, {Type::Completed, message.request_id, status_});
            return;
        case Type::Cancel:
            cancelWorkLocked(id, message);
            return;
        case Type::ApprovalReply:
            replyToApprovalLocked(id, message);
            return;
        default:
            admitWorkLocked(id, message);
        }
    }

    /**
     * The payload depends on the requested operation:
     * open_chat {"cwd":"/home/dev/project","profile":"qwen35","epoch":2,"debug":false}
     * ask {"text":"Hello","profile":"qwen35","epoch":2}
     * turn {"text":"Hello","epoch":2}.
     * Admission can send an error immediately. Accepted work is passed to the executor.
     */
    void admitWorkLocked(ConnectionId id, const Message &message) {
        const auto number = message.request_id;
        const auto &payload = message.payload;
        switch (message.type) {
        case Type::OpenChat:
            require(payload.contains("cwd") && payload["cwd"].is_string() &&
                    (payload.size() == 3 || (payload.size() == 4 && payload.contains("debug") &&
                                             payload["debug"].is_boolean())));
            break;
        case Type::Ask:
        case Type::Turn:
            require(payload.contains("text") && payload["text"].is_string() &&
                    payload.size() == (message.type == Type::Ask ? 3 : 2));
            break;
        default:
            require(false);
        }
        require(payload.contains("epoch") && payload["epoch"].is_number_unsigned());
        if (message.type != Type::Turn) {
            require(payload.contains("profile") && payload["profile"].is_string());
            if (payload["profile"] != "qwen35") {
                server_.post(id, error(number, "profile_mismatch", "The daemon serves qwen35."));
                return;
            }
        }

        auto &connection = connections_[id];
        if (message.type != Type::OpenChat)
            connection.last_turn = number;
        if (status_["state"] != "ready") {
            server_.post(id,
                         error(number, "not_ready", "The daemon is preparing inference.", true));
            return;
        }
        /**
         * The client supplies the backend epoch it observed via Status.
         * Recovery moves the daemon to a new epoch, so an old request cannot
         * enter the replacement worker just because it is ready again.
         */
        if (payload["epoch"] != status_["epoch"]) {
            server_.post(
                id, error(number, "stale_epoch", "Inference changed. Submit a new prompt.", true));
            return;
        }
        if (active_) {
            server_.post(id, error(number, "busy", "Another request is in progress.", true));
            return;
        }
        if ((message.type == Type::OpenChat && connection.chat) ||
            (message.type == Type::Turn && !connection.chat)) {
            server_.post(
                id, error(number, "session_state", "The chat session is in an invalid state."));
            return;
        }

        active_ = std::make_shared<Work>(id, message, connection.chat, server_, resume_stamp_,
                                         resume_clock_);
        wakeup_.notify_one();
    }

    void requestRecovery() {
        std::lock_guard lock(mutex_);
        checkResumeLocked();
    }

    void checkResumeLocked() {
        if (recovering_ || status_["state"] == "unavailable" || stopping_.isCancellationRequested())
            return;
        const auto sample = resume_clock_();
        if (!resume_stamp_) {
            resume_stamp_ = sample;
            return;
        }
        if (compareResumeSamples(resume_stamp_, sample) != ResumeState::Resumed)
            return;
        if (status_["state"] == "ready")
            publishPendingLocked();
        recovering_ = true;
        if (active_)
            active_->cancel();
        wakeup_.notify_one();
    }

    void publishPendingLocked() {
        status_["state"] = "pending";
        status_["epoch"] = ++epoch_;
        status_.erase("device");
        status_.erase("reason");
        logEvent(STDOUT_FILENO, "octopusd pending\n");
    }

    bool startBackend() {
        {
            std::lock_guard lock(mutex_);
            resume_stamp_ = resume_clock_();
        }
        auto result = backend_.start(&stopping_);
        const bool ready = result.ready && !stopping_.isCancellationRequested();
        std::lock_guard lock(mutex_);
        checkResumeLocked();
        if (recovering_ || stopping_.isCancellationRequested())
            return ready;
        if (ready) {
            status_["state"] = "ready";
            const bool vulkan = result.device == "vulkan";
            status_["device"] = vulkan ? "vulkan" : "cpu";
            logEvent(STDOUT_FILENO, vulkan ? "octopusd ready vulkan\n" : "octopusd ready cpu\n");
            return true;
        }

        status_["state"] = "unavailable";
        status_["reason"] = "worker_failed";
        for (auto allowed : {"model_missing", "model_load_failed", "invalid_template",
                             "health_check_failed", "device_failed", "worker_start_failed",
                             "worker_timeout", "invalid_worker_configuration"}) {
            if (result.reason == allowed) {
                status_["reason"] = allowed;
                break;
            }
        }
        logEvent(STDERR_FILENO, "octopusd unavailable\n");
        return false;
    }

    Message openSession(Work &work) {
        const auto id = work.request.request_id;
        const auto &payload = work.request.payload;
        std::shared_ptr<const infra::os::ExecutionContext> context;
        try {
            context =
                std::make_shared<infra::os::ExecutionContext>(payload["cwd"].get<std::string>());
        } catch (const std::exception &) {
            return error(id, "invalid_cwd", "The session directory could not be opened.");
        }
        if (!tools_)
            return error(id, "catalog_unavailable", "The tool catalog could not be loaded.");
        try {
            work.chat = std::make_shared<Session>(runtime_, std::move(context), *tools_, history_,
                                                  payload.value("debug", false));
        } catch (const std::exception &) {
            return error(id, "catalog_unavailable", "The tool catalog could not be loaded.");
        }
        return {Type::Completed, id};
    }

    Message ask(Work &work, const std::string &text) {
        const auto id = work.request.request_id;
        llm::Conversation conversation;
        llm::appendUserInput(conversation, text);
        auto request = chat::makeConversationRequest(chat::conversationGeneration(), conversation,
                                                     chat::hostOperatingSystem());
        request.cancellation = &work.cancellation;
        auto result = runtime_.complete(request);
        if (work.cancellation.isCancellationRequested() ||
            (result && result.value().finish_reason == llm::FinishReason::Cancelled))
            return {Type::Cancelled, id};
        if (!result)
            return error(id, "inference_failed", "Inference could not complete the request.");
        if (!result.value().response.tool_calls.empty())
            return error(id, "unexpected_tool",
                         "Model returned an unexpected tool call in ask mode.");
        return completed(work, result.value().response.text);
    }

    Message turn(Work &work, const std::string &text) {
        const auto id = work.request.request_id;
        auto &session = *work.chat;
        session.approval.work = &work;

        struct ResetApproval {
            SessionApproval &approval;

            ~ResetApproval() { approval.work = nullptr; }
        } reset{session.approval};

        Activity activity(work);
        chat::ToolTrace trace;
        chat::GenerationTrace generation;
        /**
         * Opt-in debug_trace payload examples:
         * {"event":"generation","duration_ms":8,"success":true,"generated_tokens":6}
         * {"event":"tool_result","call_id":"call-1","tool":"os.exec","arguments":{"command":"pwd"},
         * "duration_ms":2.5,"result":{"status":"success"}}.
         */
        if (session.debug) {
            trace = [&](const auto &call, const Json &result, auto elapsed) {
                const auto duration =
                    elapsed ? Json(std::chrono::duration<double, std::milli>(*elapsed).count())
                            : Json(nullptr);
                work.send(Type::DebugTrace, {{"event", "tool_result"},
                                             {"call_id", call.id},
                                             {"tool", call.identity},
                                             {"arguments", call.arguments},
                                             {"duration_ms", duration},
                                             {"result", result}});
            };
            generation = [&](auto elapsed, const auto &result) {
                Json record{
                    {"event", "generation"},
                    {"duration_ms", std::chrono::duration<double, std::milli>(elapsed).count()},
                    {"success", result.hasValue()}};
                if (result)
                    record["generated_tokens"] = result.value().generated_tokens;
                work.send(Type::DebugTrace, std::move(record));
            };
        }
        const auto limit = session.historyLimit();
        if (limit == 0)
            return error(id, "history_limit", "The conversation history limit was reached.", true);
        auto turn =
            session.runtime.turn(text, &work.cancellation, nullptr,
                                 session.debug ? nullptr : &activity, trace, generation, limit);
        work.answer_committed = turn.status == chat::TurnStatus::Completed;
        if (work.cancellation.isCancellationRequested())
            return {Type::Cancelled, id};
        switch (turn.status) {
        case chat::TurnStatus::Completed:
            return completed(work, turn.value().response.text);
        case chat::TurnStatus::Cancelled:
            return {Type::Cancelled, id};
        case chat::TurnStatus::Denied:
            return error(id, "denied", "Tool approval declined or unavailable.", true);
        case chat::TurnStatus::InterruptedBudget:
            return error(id, "turn_limit", "The turn or conversation limit was reached.", true);
        case chat::TurnStatus::InterruptedProtocol:
            return error(id, "model_response", "The model returned an invalid response.", true);
        case chat::TurnStatus::InfrastructureFailure:
            return error(id, "inference_failed", "Inference could not complete the request.");
        }
        return error(id, "inference_failed", "Inference could not complete the request.");
    }

    Message runWork(Work &work) {
        if (work.cancellation.isCancellationRequested())
            return {Type::Cancelled, work.request.request_id};
        if (work.request.type == Type::OpenChat)
            return openSession(work);
        const auto &text = work.request.payload["text"].get_ref<const std::string &>();
        return work.request.type == Type::Ask ? ask(work, text) : turn(work, text);
    }

    Message executeWork(Work &work) {
        backend_.set_cancellation(&work.cancellation);

        Message result{Type::Error, work.request.request_id};
        try {
            result = runWork(work);
        } catch (...) {
            result = error(work.request.request_id, "request_failed",
                           "The daemon could not complete the request.");
        }
        backend_.set_cancellation(nullptr);
        return result;
    }

    struct ExecutorInput {
        std::shared_ptr<Work> work;
        bool recovery_requested;
    };

    ExecutorInput waitForWork() {
        /* Release native module owners after dropping the admission mutex. */
        std::vector<std::shared_ptr<Session>> retired;
        std::unique_lock lock(mutex_);
        wakeup_.wait_for(lock, 200ms, [&] {
            return active_ || recovering_ || !retired_.empty() ||
                   stopping_.isCancellationRequested();
        });
        retired.swap(retired_);
        return {active_, recovering_};
    }

    /**
     * Examples on the original request ID: open_chat ends in completed {},
     * a cancelled turn ends in cancelled {}, and a turn with text ends in
     * completed {"text":"Hello!"} after any assistant_chunk frames.
     */
    bool publishResultLocked(Work &work, Message result, bool lost_backend) {
        if (result.type == Type::Error &&
            result.payload.value("code", "") == std::string_view("catalog_unavailable"))
            status_["chat_available"] = false;

        const auto connection = connections_.find(work.connection);
        if (connection == connections_.end())
            return false;

        if (work.cancellation.isCancellationRequested()) {
            result = {Type::Cancelled, work.request.request_id};
        } else if (lost_backend && result.type == Type::Error) {
            result = error(work.request.request_id, "backend_restarted",
                           "Inference was interrupted. Submit a new prompt after recovery.", true);
        }

        if (result.type != Type::Completed) {
            server_.post(work.connection, result);
            return false;
        }
        if (work.request.type == Type::OpenChat) {
            connection->second.chat = work.chat;
            status_["chat_available"] = true;
        }
        for (const auto &chunk : work.response_chunks) {
            if (!server_.post(work.connection, chunk))
                return false;
        }
        return server_.post(work.connection, result);
    }

    struct FinishedWork {
        Work &work;
        Message result;
    };

    bool finishWork(std::optional<FinishedWork> finished, bool lost_backend) {
        bool recover;
        bool answer_published = false;
        {
            std::lock_guard lock(mutex_);
            checkResumeLocked();
            recover = std::exchange(recovering_, false) || lost_backend;
            if (lost_backend && status_["state"] == "ready")
                publishPendingLocked();
            if (finished) {
                answer_published =
                    publishResultLocked(finished->work, std::move(finished->result), lost_backend);
                /**
                 * Keep result publication and release of the active slot under
                 * the same mutex used by admission and cancellation.
                 */
                active_.reset();
            }
        }

        if (!finished || finished->work.request.type != Type::Turn)
            return recover;

        auto &work = finished->work;
        /**
         * If the final answer could not be queued, remove it from the session
         * history. The runtime keeps results for tools that already executed.
         */
        if (work.answer_committed && !answer_published)
            work.chat->runtime.withdrawLastAnswer();
        work.chat->accountHistory();
        return recover;
    }

    void execute() {
        try {
            {
                std::lock_guard lock(mutex_);
                publishPendingLocked();
            }
            bool ready = startBackend();
            while (!stopping_.isCancellationRequested()) {
                auto [work, recovery_requested] = waitForWork();
                if (stopping_.isCancellationRequested())
                    break;
                if (!work && !recovery_requested && (!ready || backend_.healthy()))
                    continue;

                std::optional<FinishedWork> finished;
                if (work)
                    finished.emplace(FinishedWork{*work, executeWork(*work)});
                const bool lost_backend = ready && !backend_.healthy();

                if (!finishWork(std::move(finished), lost_backend))
                    continue;
                if (stopping_.isCancellationRequested())
                    break;

                backend_.stop();
                ready = startBackend();
            }
        } catch (...) {
            logEvent(STDERR_FILENO, "octopusd executor_failed\n");
            failed_.store(true);
            server_.stop();
        }
        backend_.stop();
    }

  public:
    bool failed() const noexcept { return failed_.load(); }

  private:
    ipc::Server &server_;
    llm::Runtime &runtime_;
    BackendLifecycle backend_;
    std::optional<tool::TrustedToolRoot> tools_;
    std::atomic<std::size_t> history_{0};
    std::map<ConnectionId, Connection> connections_;
    /* Only the executor creates sessions, and it drains this queue before each request.
     * It can therefore hold at most one disconnect per live connection plus one new session. */
    std::vector<std::shared_ptr<Session>> retired_;
    std::shared_ptr<Work> active_;
    std::mutex mutex_;
    std::condition_variable wakeup_;
    Cancellation stopping_;
    std::atomic<bool> failed_{false};
    bool recovering_ = false;
    ResumeStamp resume_stamp_;
    const ResumeClock resume_clock_;
    std::uint64_t epoch_ = 0;
    Json status_ = {{"state", "pending"}, {"profile", "qwen35"}, {"epoch", 0}};
};

} /* namespace */

int serve(llm::Runtime &runtime, BackendLifecycle backend,
          const std::filesystem::path &tool_resources, ResumeClock resume_clock) {
    for (int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
        if (fcntl(fd, F_GETFD) != -1 || errno != EBADF)
            continue;
        if (open("/dev/null", O_RDWR) != fd)
            return 1;
    }
    Signals signals;
    try {
        ipc::Server server;
        logEvent(STDOUT_FILENO, "octopusd started\n");
        if (server.usedFallback())
            logEvent(STDERR_FILENO, "octopusd using_home_runtime_directory\n");
        Service service(server, runtime, std::move(backend), tool_resources, resume_clock);
        service.run(signals);
        logEvent(STDOUT_FILENO, "octopusd stopped\n");
        return service.failed() ? 1 : 0;
    } catch (const ipc::Error &failure) {
        logEvent(STDERR_FILENO, failure.code == ipc::ErrorCode::occupied
                                    ? "octopusd endpoint_occupied\n"
                                    : "octopusd endpoint_failed\n");
        return 1;
    }
}

} /* namespace octopus::daemon */
