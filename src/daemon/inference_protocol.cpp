#include "inference_protocol.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <poll.h>
#include <sys/socket.h>

namespace octopus::daemon::inference_protocol {
namespace {

using namespace std::chrono_literals;

bool cancelled(const llm::CancellationToken *token) {
    return token != nullptr && token->isCancellationRequested();
}

bool wait(int fd, short events, Clock::time_point deadline, bool check_cancellation) {
    int timeout = -1;
    if (deadline != Clock::time_point::max() || check_cancellation) {
        const auto remaining = deadline - Clock::now();
        if (remaining <= Clock::duration::zero()) {
            return false;
        }
        const auto cap = check_cancellation ? 20ms : std::chrono::milliseconds(INT_MAX);
        const auto milliseconds = std::chrono::ceil<std::chrono::milliseconds>(
            std::min(remaining, std::chrono::duration_cast<Clock::duration>(cap)));
        timeout = static_cast<int>(milliseconds.count());
    }
    pollfd request{fd, events, 0};
    return poll(&request, 1, timeout) >= 0 || errno == EINTR;
}

bool sendBytes(int fd, const unsigned char *bytes, std::size_t length, Clock::time_point deadline,
               const llm::CancellationToken *cancellation) {
    while (length != 0 && !cancelled(cancellation) && Clock::now() < deadline) {
        const auto sent = send(fd, bytes, length, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent > 0) {
            bytes += sent;
            length -= static_cast<std::size_t>(sent);
            continue;
        }
        if (sent == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
            return false;
        if (!wait(fd, POLLOUT, deadline, cancellation != nullptr))
            return false;
    }
    return length == 0;
}

class Reader {
  public:
    Reader(int fd, Clock::time_point deadline, const llm::CancellationToken *cancellation,
           Clock::duration cancel_grace)
        : fd_(fd), deadline_(deadline), cancellation_(cancellation), cancel_grace_(cancel_grace) {}

    bool receive(unsigned char *bytes, std::size_t length) {
        while (length != 0) {
            if (!cancel_sent_ && cancelled(cancellation_)) {
                deadline_ = std::min(deadline_, Clock::now() + cancel_grace_);
                /**
                 * Cancellation sends the standalone byte ff while a reply is pending.
                 * There is no length prefix or MessagePack object around that byte.
                 */
                if (!sendBytes(fd_, &cancel_byte, 1, deadline_, nullptr)) {
                    return false;
                }
                cancel_sent_ = true;
            }
            if (Clock::now() >= deadline_) {
                return false;
            }
            const auto received = recv(fd_, bytes, length, MSG_DONTWAIT);
            if (received > 0) {
                bytes += received;
                length -= static_cast<std::size_t>(received);
                continue;
            }
            if (received == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK))
                return false;
            if (!wait(fd_, POLLIN, deadline_, cancellation_ != nullptr && !cancel_sent_))
                return false;
        }
        return true;
    }

  private:
    int fd_;
    Clock::time_point deadline_;
    const llm::CancellationToken *cancellation_;
    Clock::duration cancel_grace_;
    bool cancel_sent_ = false;
};

class ShapeLimits final : public nlohmann::json_sax<Json> {
  public:
    bool null() override { return count(); }

    bool boolean(bool) override { return count(); }

    bool number_integer(number_integer_t) override { return count(); }

    bool number_unsigned(number_unsigned_t) override { return count(); }

    bool number_float(number_float_t, const string_t &) override { return count(); }

    bool string(string_t &) override { return count(); }

    bool binary(binary_t &) override { return false; }

    bool key(string_t &) override { return count(); }

    bool start_object(std::size_t length) override { return open(length); }

    bool end_object() override { return close(); }

    bool start_array(std::size_t length) override { return open(length); }

    bool end_array() override { return close(); }

    bool parse_error(std::size_t, const std::string &,
                     const nlohmann::detail::exception &) override {
        return false;
    }

  private:
    static constexpr std::size_t max_nodes = 262144;

    bool count() { return ++nodes_ <= max_nodes; }

    bool open(std::size_t length) { return length <= max_nodes && ++depth_ <= 48 && count(); }

    bool close() {
        --depth_;
        return true;
    }

    std::size_t nodes_ = 0;
    std::size_t depth_ = 0;
};

} /* namespace */

/**
 * The private worker channel sends length-prefixed MessagePack. As with the
 * public socket, the receiver must assemble the header and payload from
 * arbitrary stream reads.
 *
 * Example for {"device":"vulkan","id":1}. The first four bytes encode the
 * payload length in big-endian order. The 19 bytes after the bar are the map.
 * 00 00 00 13 | 82 a6 64 65 76 69 63 65 a6 76 75 6c 6b 61 6e a2 69 64 01
 */
WriteResult writeMessage(int fd, const Json &message, Clock::time_point deadline,
                         const llm::CancellationToken *cancellation) {
    const auto bytes = Json::to_msgpack(message);
    const auto size = bytes.size();
    if (size == 0 || size > max_message) {
        return WriteResult::TooLarge;
    }
    const std::array<unsigned char, 4> header{
        static_cast<unsigned char>(size >> 24), static_cast<unsigned char>(size >> 16),
        static_cast<unsigned char>(size >> 8), static_cast<unsigned char>(size)};
    return sendBytes(fd, header.data(), header.size(), deadline, cancellation) &&
                   sendBytes(fd, bytes.data(), size, deadline, cancellation)
               ? WriteResult::Sent
               : WriteResult::Disconnected;
}

std::optional<Json> readMessage(int fd, Clock::time_point deadline, bool accept_late_cancel,
                                const llm::CancellationToken *cancellation,
                                Clock::duration cancel_grace) {
    Reader reader(fd, deadline, cancellation, cancel_grace);
    std::array<unsigned char, 4> header{};
    do {
        if (!reader.receive(header.data(), 1)) {
            return std::nullopt;
        }
    } while (accept_late_cancel && header.front() == cancel_byte);
    if (!reader.receive(header.data() + 1, header.size() - 1)) {
        return std::nullopt;
    }
    std::uint32_t size = 0;
    for (const auto byte : header) {
        size = (size << 8) | byte;
    }
    if (size == 0 || size > max_message) {
        return std::nullopt;
    }

    std::vector<unsigned char> bytes(size);
    if (!reader.receive(bytes.data(), bytes.size())) {
        return std::nullopt;
    }
    ShapeLimits limits;
    if (!Json::sax_parse(bytes, &limits, Json::input_format_t::msgpack)) {
        return std::nullopt;
    }
    auto decoded = Json::from_msgpack(bytes, true, false);
    if (!decoded.is_object()) {
        return std::nullopt;
    }
    return decoded;
}

Json encode(const llm::ChatTemplateRequest &request) {
    auto messages = Json::array();
    for (const auto &message : request.messages) {
        auto calls = Json::array();
        for (const auto &call : message.tool_calls) {
            calls.push_back(
                {{"id", call.id}, {"identity", call.identity}, {"arguments", call.arguments}});
        }
        messages.push_back({{"role", message.role},
                            {"content", message.content},
                            {"calls", std::move(calls)},
                            {"call_id", message.tool_call_id}});
    }

    auto tools = Json::array();
    for (const auto &tool : request.tools) {
        tools.push_back({{"category", tool.category},
                         {"name", tool.name},
                         {"description", tool.description},
                         {"parameters", tool.parameters},
                         {"permissions", tool.permissions},
                         {"output_schema", tool.output_schema},
                         {"guidance", tool.guidance}});
    }

    return {{"messages", std::move(messages)},
            {"tools", std::move(tools)},
            {"add_generation_prompt", request.add_generation_prompt},
            {"reasoning", request.reasoning}};
}

llm::ChatTemplateRequest decodeTemplate(const Json &value) {
    llm::ChatTemplateRequest request;
    request.add_generation_prompt = value.at("add_generation_prompt").get<bool>();
    request.reasoning = value.at("reasoning").get<llm::TemplateReasoningPolicy>();
    for (const auto &message : value.at("messages")) {
        llm::TemplateMessage decoded{message.at("role").get<std::string>(),
                                     message.at("content").get<std::string>()};
        decoded.tool_call_id = message.at("call_id").get<std::string>();
        for (const auto &call : message.at("calls")) {
            decoded.tool_calls.push_back({call.at("id").get<std::string>(),
                                          call.at("identity").get<std::string>(),
                                          call.at("arguments")});
        }
        request.messages.push_back(std::move(decoded));
    }
    for (const auto &tool : value.at("tools")) {
        request.tools.push_back({tool.at("category").get<std::string>(),
                                 tool.at("name").get<std::string>(),
                                 tool.at("description").get<std::string>(), tool.at("parameters"),
                                 tool.at("permissions").get<std::vector<std::string>>(),
                                 tool.at("output_schema"), tool.at("guidance").get<std::string>()});
    }
    return request;
}

Json encode(const llm::CompiledPrompt &prompt, const llm::GenerationOptions &options) {
    return {{"prompt", prompt.text},
            {"stops", prompt.stop_strings},
            {"max_tokens", options.max_tokens},
            {"sampler_profile", options.sampler_profile},
            {"repeat_last_n", options.repeat_last_n},
            {"repeat_penalty", options.repeat_penalty},
            {"frequency_penalty", options.frequency_penalty},
            {"presence_penalty", options.presence_penalty},
            {"quiet", options.quiet}};
}

llm::CompiledPrompt decodePrompt(const Json &value) {
    return {value.at("prompt").get<std::string>(),
            value.at("stops").get<std::vector<std::string>>()};
}

llm::GenerationOptions decodeOptions(const Json &value) {
    return {value.at("max_tokens").get<int>(),
            value.at("sampler_profile").get<llm::SamplerProfile>(),
            value.at("repeat_last_n").get<int>(),
            value.at("repeat_penalty").get<float>(),
            value.at("frequency_penalty").get<float>(),
            value.at("presence_penalty").get<float>(),
            value.at("quiet").get<bool>()};
}

} /* namespace octopus::daemon::inference_protocol */
