#include "cli/terminal/text.hpp"
#include "octopus/cli/terminal_renderer.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>
#include <ostream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace octopus {

namespace {

std::string responseEmptyLine(const TerminalCapabilities &capabilities) {
    const auto background = capabilities.interactive_session && capabilities.erase_line
                                ? cli_detail::responseBackgroundPrefix(capabilities)
                                : std::string{};
    return background.empty() ? std::string("\n") : background + "\x1b[K\x1b[0m\n";
}

void ensureTranscriptEnding(std::string &output, const TerminalCapabilities &capabilities) {
    while (!output.empty() && output.back() == '\n') {
        output.pop_back();
    }
    output += "\n" + responseEmptyLine(capabilities);
}

} /* namespace */

std::string formatToolDuration(std::chrono::steady_clock::duration elapsed) {
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    if (elapsed <= std::chrono::seconds{1})
        return std::to_string(milliseconds) + "ms";
    auto seconds = milliseconds / 1000;
    auto tenths = (milliseconds % 1000 + 50) / 100;
    if (tenths == 10) {
        ++seconds;
        tenths = 0;
    }
    return std::to_string(seconds) + "." + std::to_string(tenths) + "s";
}

TranscriptRenderer::TranscriptRenderer(std::ostream &out, TerminalCapabilities capabilities,
                                       WidthQuery width_query,
                                       std::chrono::milliseconds spinner_interval)
    : out_(out), capabilities_(std::move(capabilities)), width_query_(std::move(width_query)),
      spinner_interval_(std::max(spinner_interval, std::chrono::milliseconds{1})) {}

TranscriptRenderer::~TranscriptRenderer() noexcept { clearActivity(); }

void TranscriptRenderer::beginTurn() {
    std::lock_guard<std::mutex> lock(output_mutex_);
    response_started_ = false;
    tool_completed_ = false;
}

void TranscriptRenderer::beginApproval() {
    stopSpinner();
    std::lock_guard<std::mutex> lock(output_mutex_);
    out_ << (response_started_ ? responseEmptyLine(capabilities_) : std::string("\n"));
    response_started_ = true;
}

void TranscriptRenderer::showThinking() {
    stopSpinner();
    writeActivity("Thinking...", false);
}

void TranscriptRenderer::finishThinking(std::chrono::steady_clock::duration elapsed) {
    std::lock_guard<std::mutex> lock(output_mutex_);
    if (!activity_visible_) {
        return;
    }
    writeActivityLocked("Thought for " + formatElapsed(elapsed) + ".", true);
}

void TranscriptRenderer::startSpinner() {
    stopSpinner();
    const auto width = currentWidth();
    if (!capabilities_.interactive_session || !capabilities_.cursor_control ||
        !capabilities_.erase_line || !width.has_value() || *width < 4) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(output_mutex_);
        spinner_stop_requested_ = false;
        activity_label_.clear();
        tool_completed_ = false;
        spinner_separator_visible_ = true;
        spinner_separator_width_ = width;
        out_ << (response_started_ ? responseEmptyLine(capabilities_) : std::string("\n"));
        detail_disabled_ = false;
        {
            std::lock_guard<std::mutex> detail_lock(detail_mutex_);
            detail_tail_.clear();
            detail_stream_.clear();
            detail_pending_.clear();
        }
        writeActivityLocked(capabilities_.utf8 ? "\xE2\xA0\x8B" : "|", false);
    }
    try {
        spinner_thread_ = std::thread(&TranscriptRenderer::runSpinner, this);
    } catch (...) {
        std::lock_guard<std::mutex> lock(output_mutex_);
        spinner_stop_requested_ = true;
        clearActivityLocked();
        removeSpinnerSeparatorLocked();
    }
}

void TranscriptRenderer::updateActivity(std::string_view label) {
    auto text = sanitizeTerminalText(label);
    for (char &byte : text)
        if (byte == '\n' || byte == '\t')
            byte = ' ';
    std::lock_guard<std::mutex> lock(output_mutex_);
    if (spinner_stop_requested_)
        return;
    if (activity_label_.empty()) {
        if (activity_visible_)
            clearActivityLocked();
        if (tool_completed_)
            removeSpinnerSeparatorLocked();
        else
            spinner_separator_visible_ = false;
    }
    response_started_ = true;
    activity_label_ = std::move(text);
    writeActivityLocked((capabilities_.utf8 ? "• " : "* ") + activity_label_, false);
}

void TranscriptRenderer::updateActivityDetail(std::string_view stream, std::string_view text) {
    std::unique_lock<std::mutex> lock(detail_mutex_, std::try_to_lock);
    if (!lock.owns_lock())
        return;
    constexpr std::size_t limit = 2048;
    auto prefix = sanitizeTerminalText(stream.substr(0, 32));
    for (char &byte : prefix)
        if (byte == '\n' || byte == '\t')
            byte = ' ';
    if (detail_stream_ != prefix) {
        detail_stream_ = prefix;
        if (!detail_tail_.empty() && detail_tail_.back() != '\n')
            detail_tail_ += '\n';
    }
    if (detail_pending_.size() >= 8 && detail_pending_.count(prefix) == 0)
        detail_pending_.clear();
    std::string input = std::move(detail_pending_[prefix]);
    detail_pending_[prefix].clear();
    input.append(text);
    std::size_t offset = 0;
    while (offset < input.size()) {
        const auto byte = static_cast<unsigned char>(input[offset]);
        const std::size_t length = byte >= 0xc2 && byte <= 0xdf   ? 2
                                   : byte >= 0xe0 && byte <= 0xef ? 3
                                   : byte >= 0xf0 && byte <= 0xf4 ? 4
                                                                  : 1;
        if (length > input.size() - offset) {
            detail_pending_[prefix] = input.substr(offset);
            break;
        }
        const auto decoded = cli_detail::decodeCodePoint(input, offset);
        const auto consumed = decoded.valid ? decoded.bytes : std::size_t{1};
        auto piece = sanitizeTerminalText(std::string_view(input).substr(offset, consumed));
        offset += consumed;
        for (std::size_t i = 0; i < piece.size(); ++i) {
            if (detail_tail_.empty() || detail_tail_.back() == '\n')
                detail_tail_ += prefix + ": ";
            detail_tail_ += piece[i];
        }
    }
    if (detail_tail_.size() > limit) {
        auto start = detail_tail_.size() - limit;
        while (start < detail_tail_.size() &&
               (static_cast<unsigned char>(detail_tail_[start]) & 0xc0U) == 0x80U)
            ++start;
        detail_tail_.erase(0, start);
        auto newline = detail_tail_.find('\n');
        if (newline != std::string::npos)
            detail_tail_.erase(0, newline + 1);
        else
            detail_tail_.insert(0, prefix + ": ");
    }
    std::size_t lines = 0;
    for (std::size_t i = detail_tail_.size(); i > 0; --i) {
        if (detail_tail_[i - 1] == '\n' && ++lines == 3) {
            detail_tail_.erase(0, i);
            break;
        }
    }
}

void TranscriptRenderer::finishActivity(std::string_view label, bool error) {
    auto text = sanitizeTerminalText(label);
    for (char &byte : text)
        if (byte == '\n' || byte == '\t')
            byte = ' ';
    std::lock_guard<std::mutex> lock(output_mutex_);
    if (spinner_stop_requested_ || !activity_visible_)
        return;
    const auto width = currentWidth();
    if (!width || *width < 4)
        return;

    const auto completed = (capabilities_.utf8 ? "• " : "* ") + activity_label_ + "     " + text;
    clearActivityLocked();
    std::string output;
    const auto background = cli_detail::responseBackgroundPrefix(capabilities_);
    std::size_t offset = 0;
    while (offset < completed.size()) {
        const auto begin = offset;
        std::size_t cells = 0;
        while (offset < completed.size()) {
            const auto decoded = cli_detail::decodeCodePoint(completed, offset);
            const auto count = cli_detail::terminalCellWidth(decoded.value);
            if (cells + count >= *width)
                break;
            cells += count;
            offset += decoded.bytes;
        }
        if (offset == begin)
            break;
        output += background;
        if (error && capabilities_.color)
            output += "\x1b[31m";
        else
            output += cli_detail::mutedForegroundPrefix(capabilities_);
        output.append(completed, begin, offset - begin);
        if (!background.empty())
            output += "\x1b[K";
        if (capabilities_.sgr_attributes)
            output += "\x1b[0m";
        output += "\n";
    }
    out_.write(output.data(), static_cast<std::streamsize>(output.size()));
    out_.flush();
    activity_label_.clear();
    tool_completed_ = true;
    {
        std::lock_guard<std::mutex> detail_lock(detail_mutex_);
        detail_tail_.clear();
        detail_stream_.clear();
        detail_pending_.clear();
    }
}

void TranscriptRenderer::stopSpinner() noexcept {
    {
        std::lock_guard<std::mutex> lock(output_mutex_);
        spinner_stop_requested_ = true;
    }
    /**
     * Join without holding output_mutex_: the spinner must reacquire it to
     * observe the stop request and exit.
     */
    spinner_wakeup_.notify_all();
    if (spinner_thread_.joinable()) {
        spinner_thread_.join();
    }
    std::lock_guard<std::mutex> lock(output_mutex_);
    clearActivityLocked();
    removeSpinnerSeparatorLocked();
}

void TranscriptRenderer::clearActivity() noexcept { stopSpinner(); }

void TranscriptRenderer::renderAssistant(std::string_view markdown) {
    clearActivity();
    /**
     * Sanitize before parsing and also use that text as the fallback for
     * redirected output or a Markdown conversion failure.
     */
    const std::string sanitized = sanitizeTerminalText(markdown);
    std::string encoded;
    if (capabilities_.interactive_session && capabilities_.sgr_attributes) {
        try {
            const auto document = parseMarkdown(sanitized, currentWidth(), capabilities_.utf8);
            if (document.has_value()) {
                encoded = encodeTerminalDocument(
                    *document,
                    {capabilities_.sgr_attributes, capabilities_.color,
                     capabilities_.color ? capabilities_.response_background : std::nullopt,
                     capabilities_.truecolor, capabilities_.erase_line,
                     capabilities_.terminal_background});
            } else {
                encoded = sanitized;
            }
        } catch (...) {
            encoded = sanitized;
        }
    } else {
        encoded = sanitized;
    }
    ensureTranscriptEnding(encoded, capabilities_);
    if (capabilities_.interactive_session) {
        const auto background =
            tool_completed_ ? cli_detail::responseBackgroundPrefix(capabilities_) : std::string{};
        const auto separator =
            background.empty() ? std::string("\n") : background + "\x1b[K\x1b[0m\n";
        encoded.insert(0, separator);
    }
    std::lock_guard<std::mutex> lock(output_mutex_);
    out_.write(encoded.data(), static_cast<std::streamsize>(encoded.size()));
    out_.flush();
}

void TranscriptRenderer::finishTurn() noexcept {}

std::optional<std::size_t> TranscriptRenderer::currentWidth() const {
    if (width_query_) {
        return width_query_();
    }
    return capabilities_.columns;
}

void TranscriptRenderer::writeActivity(std::string_view text, bool permanent) {
    std::lock_guard<std::mutex> lock(output_mutex_);
    writeActivityLocked(text, permanent);
}

void TranscriptRenderer::writeActivityLocked(std::string_view text, bool permanent) {
    if (!capabilities_.interactive_session || !capabilities_.cursor_control ||
        !capabilities_.erase_line) {
        return;
    }
    const std::optional<std::size_t> width = currentWidth();
    if (!width.has_value() || *width < 4) {
        if (detail_rows_) {
            out_ << '\n';
            out_.flush();
            detail_rows_ = 0;
            detail_disabled_ = true;
            activity_visible_ = false;
        }
        return;
    }

    auto clip = [&](std::string displayed) {
        if (cli_detail::textCellWidth(displayed) >= *width) {
            const std::size_t retained = *width > 4 ? *width - 4 : 0;
            std::size_t offset = 0, cells = 0;
            while (offset < displayed.size()) {
                auto decoded = cli_detail::decodeCodePoint(displayed, offset);
                const auto count = cli_detail::terminalCellWidth(decoded.value);
                if (cells + count > retained)
                    break;
                cells += count;
                offset += decoded.bytes;
            }
            displayed.resize(offset);
            displayed += "...";
        }
        return displayed;
    };

    std::string output;
    if (detail_rows_ && detail_width_ != width) {
        /* Reflow may have changed physical rows; do not move the cursor upward. */
        output += "\n";
        detail_rows_ = 0;
        detail_disabled_ = true;
    }
    if (detail_rows_) {
        for (std::size_t i = 0; i < detail_rows_; ++i)
            output += "\r\x1b[2K\x1b[1A";
    }
    const auto background = activity_label_.empty()
                                ? std::string{}
                                : cli_detail::responseBackgroundPrefix(capabilities_);
    auto appendLine = [&](const std::string &line, bool detail = false) {
        if (detail && background.empty()) {
            output += line;
            return;
        }
        output += background;
        if (spinner_thread_.joinable()) {
            if (activity_label_.empty())
                output += capabilities_.sgr_attributes ? "\x1b[2m" : "";
            else
                output += cli_detail::mutedForegroundPrefix(capabilities_);
        }
        output += line;
        if (!background.empty())
            output += "\x1b[K";
        output += "\x1b[0m";
    };
    output += "\r\x1b[2K";
    appendLine(clip(std::string(text)));
    detail_rows_ = 0;
    if (!permanent && !detail_disabled_ && *width >= 20) {
        std::string tail;
        {
            std::unique_lock<std::mutex> lock(detail_mutex_, std::try_to_lock);
            if (lock.owns_lock())
                tail = detail_tail_;
        }
        if (!tail.empty()) {
            std::vector<std::string> lines;
            std::size_t pos = 0;
            while (pos < tail.size()) {
                auto end = tail.find('\n', pos);
                auto line = tail.substr(pos, end == std::string::npos ? end : end - pos);
                for (char &byte : line)
                    if (byte == '\t' || byte == '\r')
                        byte = ' ';
                if (!line.empty())
                    lines.push_back(std::move(line));
                if (end == std::string::npos)
                    break;
                pos = end + 1;
            }
            if (lines.size() > 2)
                lines.erase(lines.begin(), lines.end() - 2);
            output += "\n\r\x1b[2K";
            appendLine("--- output ---", true);
            ++detail_rows_;
            for (const auto &line : lines) {
                output += "\n\r\x1b[2K";
                appendLine(clip(line), true);
                ++detail_rows_;
            }
            output += "\n\r\x1b[2K";
            appendLine("--------------", true);
            ++detail_rows_;
            detail_width_ = width;
        }
    }
    if (permanent)
        output.push_back('\n');
    out_.write(output.data(), static_cast<std::streamsize>(output.size()));
    out_.flush();
    activity_visible_ = !permanent;
}

void TranscriptRenderer::clearActivityLocked() noexcept {
    if (!activity_visible_) {
        return;
    }
    try {
        std::string clear;
        if (detail_rows_ && currentWidth() == detail_width_) {
            for (std::size_t i = 0; i < detail_rows_; ++i)
                clear += "\r\x1b[2K\x1b[1A";
        } else if (detail_rows_) {
            clear += "\n";
        }
        detail_rows_ = 0;
        clear += "\r\x1b[2K\x1b[0m";
        out_.write(clear.data(), static_cast<std::streamsize>(clear.size()));
        out_.flush();
    } catch (...) {
    }
    activity_visible_ = false;
}

void TranscriptRenderer::removeSpinnerSeparatorLocked() noexcept {
    if (!spinner_separator_visible_)
        return;
    try {
        if (currentWidth() == spinner_separator_width_) {
            out_ << "\r\x1b[1A";
            out_.flush();
        }
    } catch (...) {
    }
    spinner_separator_visible_ = false;
}

void TranscriptRenderer::runSpinner() noexcept {
    constexpr std::array<std::string_view, 8> kUtf8Frames{
        "\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8",
        "\xE2\xA0\xBC", "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7"};
    constexpr std::array<std::string_view, 4> kAsciiFrames{"|", "/", "-", "\\"};
    std::size_t frame = 1;
    std::unique_lock<std::mutex> lock(output_mutex_);
    while (!spinner_stop_requested_) {
        if (spinner_wakeup_.wait_for(lock, spinner_interval_,
                                     [this] { return spinner_stop_requested_; })) {
            break;
        }
        try {
            if (activity_label_.empty() && !spinner_separator_visible_) {
                const auto width = currentWidth();
                if (width && *width >= 4) {
                    out_ << (response_started_ ? responseEmptyLine(capabilities_)
                                               : std::string("\n"));
                    spinner_separator_width_ = width;
                    spinner_separator_visible_ = true;
                }
            }
            if (!activity_label_.empty()) {
                writeActivityLocked((capabilities_.utf8 ? "• " : "* ") + activity_label_, false);
            } else if (capabilities_.utf8) {
                writeActivityLocked(kUtf8Frames[frame % kUtf8Frames.size()], false);
                frame = (frame + 1) % kUtf8Frames.size();
            } else {
                writeActivityLocked(kAsciiFrames[frame % kAsciiFrames.size()], false);
                frame = (frame + 1) % kAsciiFrames.size();
            }
        } catch (...) {
            spinner_stop_requested_ = true;
        }
    }
}

} /* namespace octopus */
