#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>

namespace octopus::ipc {

inline constexpr std::size_t max_frame_size = 256 * 1024;
inline constexpr std::uint64_t max_request_id = (1ULL << 53) - 1;

enum class Type {
    Ping,
    Status,
    OpenChat,
    Ask,
    Turn,
    ApprovalReply,
    Cancel,
    Pong,
    Completed,
    Cancelled,
    Error,
    AssistantChunk,
    ToolStarted,
    ToolDetail,
    ToolFinished,
    ApprovalRequired,
    DebugTrace
};

enum class ErrorCode { absent, timeout, interrupted, protocol, system, disconnected, occupied };

class Error : public std::runtime_error {
  public:
    Error(ErrorCode code, const std::string &message) : std::runtime_error(message), code(code) {}

    const ErrorCode code;
};

struct Message {
    Type type;
    std::uint64_t request_id;
    nlohmann::json payload = nlohmann::json::object();
};

enum class Direction { request, response };

std::string encode(const Message &message);
bool isControl(Type type) noexcept;

class Decoder {
  public:
    explicit Decoder(Direction direction) : direction_(direction) {}

    void push(std::string_view bytes, const std::function<void(Message)> &emit);
    void finish() const;

  private:
    Direction direction_;
    std::string frame_;
};

} /* namespace octopus::ipc */
