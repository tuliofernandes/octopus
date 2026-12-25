#include "octopus/ipc/protocol.hpp"

#include <algorithm>
#include <array>
#include <ostream>
#include <streambuf>
#include <unordered_set>
#include <vector>

namespace octopus::ipc {
namespace {

constexpr std::array<std::string_view, 17> names{
    "ping",         "status",         "open_chat",     "ask",
    "turn",         "approval_reply", "cancel",        "pong",
    "completed",    "cancelled",      "error",         "assistant_chunk",
    "tool_started", "tool_detail",    "tool_finished", "approval_required",
    "debug_trace"};
constexpr int max_depth = 32;

[[noreturn]] void invalid(const char *message) { throw Error(ErrorCode::protocol, message); }

class FrameBuffer : public std::streambuf {
  public:
    std::string release() { return std::move(frame_); }

  protected:
    std::streamsize xsputn(const char *data, std::streamsize count) override {
        if (static_cast<std::size_t>(count) > max_frame_size - frame_.size())
            invalid("IPC frame exceeds byte limit");
        frame_.append(data, static_cast<std::size_t>(count));
        return count;
    }

    int_type overflow(int_type byte) override {
        if (traits_type::eq_int_type(byte, traits_type::eof()))
            return traits_type::not_eof(byte);
        const char character = traits_type::to_char_type(byte);
        xsputn(&character, 1);
        return byte;
    }

  private:
    std::string frame_;
};

Message decode(std::string_view frame, Direction direction) {
    std::vector<std::unordered_set<std::string>> object_keys;
    const nlohmann::json::parser_callback_t validate = [&](int depth,
                                                           nlohmann::json::parse_event_t event,
                                                           nlohmann::json &value) {
        using Event = nlohmann::json::parse_event_t;
        if (depth > max_depth)
            invalid("IPC frame nesting exceeds limit");
        if (event == Event::object_start)
            object_keys.emplace_back();
        else if (event == Event::object_end)
            object_keys.pop_back();
        else if (event == Event::key && !object_keys.back().insert(value.get<std::string>()).second)
            invalid("duplicate IPC object key");
        return true;
    };

    auto envelope = nlohmann::json::parse(frame, validate, false);
    if (!envelope.is_object() || envelope.size() != 4 || !envelope.contains("version") ||
        !envelope.contains("type") || !envelope.contains("request_id") ||
        !envelope.contains("payload"))
        invalid("invalid IPC envelope");
    const auto &version = envelope.at("version");
    const auto &type_name = envelope.at("type");
    const auto &id = envelope.at("request_id");
    auto &payload = envelope.at("payload");
    if (!version.is_number_integer() || version != 1)
        invalid("incompatible IPC protocol version");
    if (!type_name.is_string() || !id.is_number_unsigned() || !payload.is_object())
        invalid("invalid IPC envelope fields");
    const auto type_pos =
        std::find(names.begin(), names.end(), type_name.get_ref<const std::string &>());
    if (type_pos == names.end())
        invalid("unknown IPC message type");
    const auto type = static_cast<Type>(type_pos - names.begin());
    if ((type <= Type::Cancel) != (direction == Direction::request))
        invalid("unexpected IPC message direction");
    const auto request_id = id.get<std::uint64_t>();
    if (request_id == 0 || request_id > max_request_id)
        invalid("IPC request ID is out of range");
    return {type, request_id, std::move(payload)};
}

} /* namespace */

std::string encode(const Message &message) {
    const auto index = static_cast<std::size_t>(message.type);
    if (index >= names.size() || !message.payload.is_object() || message.request_id == 0 ||
        message.request_id > max_request_id)
        invalid("invalid IPC message");
    FrameBuffer buffer;
    std::ostream stream(&buffer);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    try {
        stream << R"({"version":1,"type":")" << names[index] << R"(","request_id":)"
               << std::to_string(message.request_id) << R"(,"payload":)" << message.payload
               << "}\n";
    } catch (const nlohmann::json::exception &) {
        invalid("unable to encode IPC message");
    }
    return buffer.release();
}

bool isControl(Type type) noexcept { return type == Type::Cancel || type == Type::ApprovalReply; }

/**
 * SOCK_STREAM delivers arbitrary byte ranges. Keep an incomplete NDJSON line
 * across reads and emit each complete frame, even when one read contains
 * several messages. Bound the retained bytes before appending.
 */
void Decoder::push(std::string_view bytes, const std::function<void(Message)> &emit) {
    while (!bytes.empty()) {
        const auto newline = bytes.find('\n');
        const auto count = newline == std::string_view::npos ? bytes.size() : newline;
        if (count >= max_frame_size - frame_.size())
            invalid("IPC frame exceeds byte limit");
        frame_.append(bytes.data(), count);
        if (newline == std::string_view::npos)
            return;
        auto message = decode(frame_, direction_);
        frame_.clear();
        emit(std::move(message));
        bytes.remove_prefix(newline + 1);
    }
}

void Decoder::finish() const {
    if (!frame_.empty())
        invalid("truncated IPC frame");
}

} /* namespace octopus::ipc */
