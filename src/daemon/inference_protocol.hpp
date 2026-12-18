#pragma once

#include "octopus/llm/backend.hpp"

#include <chrono>
#include <optional>

namespace octopus::daemon::inference_protocol {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
inline constexpr int channel_fd = 3;
inline constexpr unsigned char cancel_byte = 0xff;
inline constexpr std::size_t max_message = 16 * 1024 * 1024;

enum class WriteResult { Sent, TooLarge, Disconnected };

WriteResult writeMessage(int fd, const Json &message, Clock::time_point deadline,
                         const llm::CancellationToken *cancellation = nullptr);
std::optional<Json> readMessage(int fd, Clock::time_point deadline, bool accept_late_cancel = false,
                                const llm::CancellationToken *cancellation = nullptr,
                                Clock::duration cancel_grace = {});

Json encode(const llm::ChatTemplateRequest &request);
llm::ChatTemplateRequest decodeTemplate(const Json &value);
Json encode(const llm::CompiledPrompt &prompt, const llm::GenerationOptions &options);
llm::CompiledPrompt decodePrompt(const Json &value);
llm::GenerationOptions decodeOptions(const Json &value);

} /* namespace octopus::daemon::inference_protocol */
