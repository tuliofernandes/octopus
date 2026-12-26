#include "octopus/cli/remote.hpp"

#include "octopus/cli/input_editor.hpp"
#include "octopus/cli/terminal_renderer.hpp"
#include "octopus/cli/tool_approval.hpp"
#include "octopus/ipc/client.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <utility>

namespace octopus {

namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;
using ipc::Message;
using ipc::Type;
using namespace std::chrono_literals;

constexpr auto control_timeout = 2s;

std::chrono::milliseconds startupTimeout() {
    const char *setting = std::getenv("OCTOPUS_STARTUP_TIMEOUT_MS");
    if (!setting || !*setting)
        return 120s;
    std::string_view value(setting);
    long milliseconds = 0;
    const auto result = std::from_chars(value.begin(), value.end(), milliseconds);
    if (result.ec != std::errc{} || result.ptr != value.end() || milliseconds < 1 ||
        milliseconds > 600000)
        throw std::runtime_error("OCTOPUS_STARTUP_TIMEOUT_MS must be between 1 and 600000.");
    return std::chrono::milliseconds(milliseconds);
}

constexpr auto receive_interval = 100ms;
constexpr auto turn_timeout = 30min;
constexpr std::size_t max_response = 128 * 1024;

volatile sig_atomic_t interrupted = 0;

void interrupt(int) { interrupted = 1; }

class SignalHandler {
  public:
    SignalHandler() {
        interrupted = 0;
        struct sigaction action{};
        action.sa_handler = interrupt;
        sigemptyset(&action.sa_mask);
        installed_ = sigaction(SIGINT, &action, &previous_) == 0;
        if (!installed_)
            throw std::runtime_error("unable to handle terminal interruption");
    }

    ~SignalHandler() {
        if (installed_)
            sigaction(SIGINT, &previous_, nullptr);
    }

    SignalHandler(const SignalHandler &) = delete;
    SignalHandler &operator=(const SignalHandler &) = delete;

  private:
    struct sigaction previous_{};
    bool installed_ = false;
};

[[noreturn]] void protocolError() {
    throw ipc::Error(ipc::ErrorCode::protocol, "Invalid response from octopusd.");
}

class Remote {
  public:
    Remote() {
        client.connect(control_timeout);
        if (client.usedFallback())
            std::cerr << "Using the Octopus home runtime directory "
                      << sanitizeTerminalText(client.endpointPath()) << '\n';
    }

    /**
     * A call like send(Type::Turn, {{"text", "Hello"}, {"epoch", 2}})
     * adds a fresh request_id. The codec adds version and the LF delimiter.
     */
    std::uint64_t send(Type type, Json payload = Json::object()) {
        if (request_ == ipc::max_request_id)
            protocolError();
        const auto id = ++request_;
        client.send({type, id, std::move(payload)}, control_timeout);
        return id;
    }

    /**
     * For request 4, a decoded reply can be completed {"text":"Hello!"}.
     * All events for that request, including any intermediate chunks, carry 4.
     */
    Message response(std::uint64_t id, std::chrono::milliseconds timeout) {
        auto reply = client.receive(timeout);
        if (reply.request_id != id)
            protocolError();
        return reply;
    }

    /**
     * Status sends {}. A ready daemon replies with completed and a payload like
     * {"state":"ready","profile":"qwen35","device":"vulkan","epoch":2,"chat_available":true}.
     * Subsequent inference requests use the reported epoch.
     */
    Json status() {
        auto reply = response(send(Type::Status), control_timeout);
        if (reply.type != Type::Completed || !reply.payload.contains("state") ||
            !reply.payload["state"].is_string() || !reply.payload.contains("profile") ||
            !reply.payload["profile"].is_string() || !reply.payload.contains("epoch") ||
            !reply.payload["epoch"].is_number_unsigned())
            protocolError();
        return std::move(reply.payload);
    }

    std::optional<std::uint64_t> ready(bool progress, Clock::time_point deadline) {
        bool announced = false;
        while (!interrupted) {
            const auto state = status();
            const auto name = state["state"].get<std::string>();
            if (name == "ready") {
                if (state["profile"] != "qwen35") {
                    std::cerr
                        << "The daemon serves a different model profile. Start it with qwen35.\n";
                    return std::nullopt;
                }
                return state["epoch"].get<std::uint64_t>();
            }
            if (name == "unavailable") {
                std::cerr << "Octopus inference unavailable ("
                          << sanitizeTerminalText(
                                 state.value("reason", std::string("worker_failed")))
                          << "). Check the model path and daemon logs, then restart octopusd.\n";
                return std::nullopt;
            }
            if (name != "pending")
                protocolError();
            if (progress && !announced) {
                std::cerr << "Octopus is preparing inference.\n";
                announced = true;
            }
            if (Clock::now() >= deadline) {
                std::cerr << "Timed out waiting for Octopus inference.\n";
                return std::nullopt;
            }
            std::this_thread::sleep_for(120ms);
        }
        return std::nullopt;
    }

    ipc::Client client;

  private:
    std::uint64_t request_ = 0;
};

class ApprovalCancellation final : public core::CancellationToken {
  public:
    ApprovalCancellation(const ipc::Client &client, Clock::time_point deadline)
        : client_(client), deadline_(deadline) {}

    bool isCancellationRequested() const noexcept override {
        if (interrupted || Clock::now() >= deadline_ || client_.buffered())
            return true;
        pollfd descriptor{client_.descriptor(), POLLIN, 0};
        return poll(&descriptor, 1, 0) > 0;
    }

  private:
    const ipc::Client &client_;
    Clock::time_point deadline_;
};

/**
 * An approval_required event can describe os.exec with call_id "call-1",
 * arguments {"command":"pwd"} and cwd "/home/dev/project". The challenge and
 * timeout_ms bind the user's decision to this particular event.
 */
void approve(Remote &remote, const Message &event, const TerminalApprovalRequester *requester) {
    const auto &data = event.payload;
    const auto ttl = data.at("timeout_ms").get<int>();
    if (ttl <= 0 || ttl > 120000)
        protocolError();
    ApprovalCancellation token(remote.client, Clock::now() + std::chrono::milliseconds(ttl));
    const auto &identity = data.at("identity").get_ref<const std::string &>();
    const auto &call = data.at("call_id").get_ref<const std::string &>();
    const auto &cwd = data.at("cwd").get_ref<const std::string &>();
    const auto permissions = data.at("permissions").get<std::vector<std::string>>();
    const auto &arguments = data.at("arguments");
    const auto &challenge = data.at("challenge").get_ref<const std::string &>();
    if (challenge.size() != 32 || call.empty() || cwd.empty() || cwd.front() != '/' ||
        !arguments.is_object())
        protocolError();

    const auto decision =
        requester ? requester->request({identity, permissions, arguments, call, cwd}, &token)
                  : tool::ApprovalDecision::Deny;
    /**
     * Control messages reuse the request ID of approval_required. Examples:
     * cancel {} or approval_reply {"call_id":"call-1","allow":true,
     * "challenge":"0123456789abcdef0123456789abcdef"}.
     */
    if (interrupted || decision == tool::ApprovalDecision::Cancel ||
        token.isCancellationRequested()) {
        remote.client.send({Type::Cancel, event.request_id}, control_timeout);
        return;
    }

    remote.client.send({Type::ApprovalReply,
                        event.request_id,
                        {{"call_id", call},
                         {"challenge", challenge},
                         {"allow", decision == tool::ApprovalDecision::Allow}}},
                       control_timeout);
}

/**
 * For example, tool_detail {"call_id":"call-1","stream":"stdout",
 * "text":"/home/dev/project\n"} appears under the turn's tool activity.
 */
void renderActivity(TranscriptRenderer &renderer, const Message &event) {
    const auto &data = event.payload;
    switch (event.type) {
    case Type::ToolStarted:
        renderer.updateActivity(data.at("label").get<std::string>());
        break;
    case Type::ToolDetail:
        renderer.updateActivityDetail(data.at("stream").get<std::string>(),
                                      data.at("text").get<std::string>());
        break;
    case Type::ToolFinished: {
        std::string text = data.value("cancelled", false) ? "Cancelled " : "";
        if (data.contains("duration_ms")) {
            const double milliseconds = data.at("duration_ms").get<double>();
            if (milliseconds < 0 ||
                milliseconds > std::chrono::duration<double, std::milli>(turn_timeout).count())
                protocolError();
            text += formatToolDuration(std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double, std::milli>(milliseconds)));
        }
        const bool failed = data.value("failed", false);
        if (failed)
            text += text.empty() ? "error" : ", error";
        if (data.contains("message"))
            text += " (" + data.at("message").get<std::string>() + ")";
        if (data.contains("summary"))
            text += (text.empty() ? "" : " ") + data.at("summary").get<std::string>();
        renderer.finishActivity(text + ".", failed);
        break;
    }
    default:
        protocolError();
    }
}

/**
 * Messages below share the turn's request ID. With a large reply,
 * assistant_chunk {"text":"Hello"} can be followed by completed {"text":""}.
 * cancel {} targets the turn, and cancelled {} or error {"code":"busy",
 * "message":"Another request is in progress.","recoverable":true} ends it.
 * Tool and approval events can arrive before the terminal reply.
 */
Message turn(Remote &remote, std::uint64_t id, TranscriptRenderer *renderer = nullptr,
             const TerminalApprovalRequester *requester = nullptr, bool debug = false) {
    std::string text;
    bool cancellation_sent = false;
    const auto deadline = Clock::now() + turn_timeout;
    auto cancel_deadline = deadline;
    while (Clock::now() < cancel_deadline) {
        if (interrupted && !cancellation_sent) {
            remote.client.send({Type::Cancel, id}, control_timeout);
            cancellation_sent = true;
            cancel_deadline = Clock::now() + 10s;
        }
        std::optional<Message> event;
        try {
            event = remote.response(id, receive_interval);
        } catch (const ipc::Error &failure) {
            if (failure.code == ipc::ErrorCode::timeout ||
                failure.code == ipc::ErrorCode::interrupted)
                continue;
            throw;
        }

        if (event->type == Type::AssistantChunk || event->type == Type::Completed) {
            const auto &piece = event->payload.at("text").get_ref<const std::string &>();
            if (piece.size() > max_response - text.size())
                protocolError();
            text += piece;
            if (event->type == Type::Completed) {
                if (interrupted)
                    return {Type::Cancelled, id};
                event->payload["text"] = std::move(text);
                return std::move(*event);
            }
            continue;
        }
        switch (event->type) {
        case Type::Error:
        case Type::Cancelled:
            return std::move(*event);
        case Type::ToolStarted:
        case Type::ToolDetail:
        case Type::ToolFinished:
            if (!renderer)
                protocolError();
            if (!interrupted)
                renderActivity(*renderer, *event);
            break;
        case Type::DebugTrace:
            /* Payload example: {"event":"generation","success":true,"generated_tokens":6}. */
            if (!debug)
                protocolError();
            std::cerr << event->payload.dump(-1, ' ', true) << '\n';
            break;
        case Type::ApprovalRequired:
            if (!renderer)
                protocolError();
            approve(remote, *event, requester);
            break;
        default:
            protocolError();
        }
    }
    throw ipc::Error(ipc::ErrorCode::timeout, "Timed out waiting for the inference result.");
}

void printError(const Message &response) {
    if (response.type != Type::Error)
        protocolError();
    const auto code = response.payload.at("code").get<std::string>();
    if (code != "denied")
        std::cerr << sanitizeTerminalText(response.payload.at("message").get<std::string>())
                  << '\n';
}

int ask(const CliOptions &options, Remote &remote) {
    SignalHandler handler;
    const auto epoch = remote.ready(false, Clock::now() + startupTimeout());
    if (!epoch)
        return interrupted ? 130 : 1;
    /**
     * ask {"text":"Say hello","profile":"qwen35","epoch":2}
     * typically returns completed {"text":"Hello!"} on the same request ID.
     */
    const auto id = remote.send(
        Type::Ask, {{"text", options.prompt}, {"profile", "qwen35"}, {"epoch", *epoch}});
    const auto reply = turn(remote, id);
    if (reply.type == Type::Cancelled)
        return 130;
    if (reply.type != Type::Completed) {
        printError(reply);
        return 1;
    }
    std::cout << sanitizeTerminalText(reply.payload.at("text").get<std::string>()) << '\n';
    return std::cout ? 0 : 1;
}

TerminalCapabilities interactiveCapabilities() {
    auto capabilities = detectTerminalCapabilities(std::cin, std::cout);
    if (!capabilities.color ||
        (capabilities.terminal_foreground && capabilities.response_background))
        return capabilities;

    const auto colors = queryTerminalColors(STDIN_FILENO, STDOUT_FILENO);
    if (colors.foreground)
        capabilities.terminal_foreground = colors.foreground;
    if (!colors.background)
        return capabilities;

    capabilities.terminal_background = colors.background;
    capabilities.response_background = deriveResponseBackground(*colors.background);
    return capabilities;
}

int chat(Remote &remote) {
    auto capabilities = interactiveCapabilities();
    const bool interactive = capabilities.interactive_session;
    const char *setting = std::getenv("OCTOPUS_DEBUG_TOOLS");
    const bool debug = setting && std::string_view(setting) == "1";
    {
        SignalHandler handler;
        const auto deadline = Clock::now() + startupTimeout();
        const auto cwd = std::filesystem::current_path().string();
        while (!interrupted) {
            const auto epoch = remote.ready(interactive, deadline);
            if (!epoch)
                return interrupted ? 130 : 1;
            /**
             * open_chat {"profile":"qwen35","epoch":2,"cwd":"/home/dev/project","debug":false}
             * returns completed {} when the daemon has attached a session to this connection.
             */
            const auto open = remote.response(
                remote.send(
                    Type::OpenChat,
                    {{"profile", "qwen35"}, {"epoch", *epoch}, {"cwd", cwd}, {"debug", debug}}),
                control_timeout);
            if (open.type == Type::Completed)
                break;
            const auto &code = open.payload.at("code");
            if (open.type != Type::Error ||
                (code != "busy" && code != "not_ready" && code != "stale_epoch") ||
                Clock::now() >= deadline) {
                printError(open);
                return 1;
            }
            std::this_thread::sleep_for(120ms);
        }
        if (interrupted)
            return 130;
    }
    if (debug)
        std::cerr << "Tool debugging may print sensitive commands and results on stderr.\n";

    InputEditor input(std::cin, std::cout,
                      interactive ? InputEditorPrompts{capabilities.utf8 ? "❯ " : "> ", "... "}
                                  : InputEditorPrompts{});
    TranscriptRenderer renderer(std::cout, capabilities,
                                [] { return queryTerminalWidth(STDOUT_FILENO); });
    TerminalApprovalRequester requester(std::cin, std::cout, renderer, interactive, !debug,
                                        std::move(capabilities));
    bool first = true;
    bool previous_input_cancelled = false;
    while (true) {
        if (interactive && !first && !previous_input_cancelled)
            std::cout << '\n';
        first = false;
        const auto entry = input.read();
        if (entry.status == InputEditorStatus::EndOfFile)
            return 0;
        if (entry.status == InputEditorStatus::Cancelled) {
            if (previous_input_cancelled)
                return 0;
            previous_input_cancelled = true;
            if (interactive)
                std::cout << "Press again to exit\n";
            continue;
        }
        previous_input_cancelled = false;
        if (interactive)
            std::cout << '\n';
        if (entry.text.empty())
            continue;

        SignalHandler handler;
        const auto epoch = remote.ready(interactive, Clock::now() + startupTimeout());
        if (!epoch) {
            if (interrupted)
                continue;
            return 1;
        }
        renderer.beginTurn();
        if (!debug)
            renderer.startSpinner();
        /**
         * turn {"text":"Hello","epoch":2} advances the session on this connection.
         * A short successful reply is completed {"text":"Hello!"}.
         */
        const auto id = remote.send(Type::Turn, {{"text", entry.text}, {"epoch", *epoch}});
        const auto reply = turn(remote, id, &renderer, &requester, debug);
        if (reply.type == Type::Completed) {
            renderer.stopSpinner();
            renderer.renderAssistant(reply.payload.at("text").get<std::string>());
            renderer.finishTurn();
            continue;
        }

        renderer.clearActivity();
        if (reply.type == Type::Error)
            printError(reply);
        renderer.finishInterruptedTurn();
        if (reply.type == Type::Error && !reply.payload.at("recoverable").get<bool>())
            return 1;
    }
}

} /* namespace */

int runRemote(const CliOptions &options) {
    try {
        Remote remote;
        switch (options.mode) {
        /**
         * ping {} expects pong {} with the same request ID. It works during model load.
         */
        case CliMode::Ping:
            if (remote.response(remote.send(Type::Ping), control_timeout).type != Type::Pong)
                protocolError();
            std::cout << "pong\n";
            return std::cout ? 0 : 1;
        case CliMode::Status: {
            const auto state = remote.status();
            const auto name = state["state"].get<std::string>();
            if (name != "ready" && name != "pending" && name != "unavailable")
                protocolError();
            std::cout << state.dump(-1, ' ', true) << '\n';
            if (!std::cout)
                return 1;
            return name == "ready" ? 0 : name == "pending" ? 2 : 3;
        }
        case CliMode::Ask:
            return ask(options, remote);
        case CliMode::Interactive:
            return chat(remote);
        }
    } catch (const ipc::Error &failure) {
        if (failure.code == ipc::ErrorCode::absent) {
            std::cerr << "Octopus daemon is absent. Start octopusd or use ./start.sh from the "
                         "checkout.\n";
            return options.mode == CliMode::Status ? 4 : 1;
        }
        if (failure.code == ipc::ErrorCode::interrupted && interrupted)
            return 130;
        std::cerr << sanitizeTerminalText(failure.what()) << '\n';
    } catch (const Json::exception &) {
        std::cerr << "Invalid response from octopusd.\n";
    } catch (const std::exception &failure) {
        std::cerr << sanitizeTerminalText(failure.what()) << '\n';
    }
    return 1;
}

} /* namespace octopus */
