#include "octopus/cli/terminal_renderer.hpp"

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <fcntl.h>
#include <future>
#include <optional>
#include <ostream>
#include <poll.h>
#include <sstream>
#include <stdlib.h>
#include <streambuf>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <thread>
#include <unistd.h>

namespace {

class RecordingBuffer final : public std::streambuf {
  public:
    std::string text;
    std::size_t writes = 0;
    std::size_t flushes = 0;

  protected:
    std::streamsize xsputn(const char *data, std::streamsize count) override {
        ++writes;
        text.append(data, static_cast<std::size_t>(count));
        return count;
    }

    int_type overflow(int_type character) override {
        if (!traits_type::eq_int_type(character, traits_type::eof())) {
            text.push_back(traits_type::to_char_type(character));
        }
        return character;
    }

    int sync() override {
        ++flushes;
        return 0;
    }
};

class ScopedFd final {
  public:
    explicit ScopedFd(int fd) : fd_(fd) {}

    ScopedFd(const ScopedFd &) = delete;
    ScopedFd &operator=(const ScopedFd &) = delete;

    ~ScopedFd() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }

    int get() const noexcept { return fd_; }

  private:
    int fd_;
};

octopus::TerminalCapabilities enhancedCapabilities() {
    octopus::TerminalCapabilities capabilities{true, true, true, true, true, true, std::size_t{80}};
    capabilities.response_background = octopus::TerminalRgb{30, 36, 44};
    capabilities.truecolor = true;
    return capabilities;
}

} /* namespace */

TEST_CASE("terminal capability policy separates NO_COLOR from controls", "[terminal-renderer]") {
    const auto colored =
        octopus::makeTerminalCapabilities(true, true, "xterm-256color", std::nullopt, true, 80);
    CHECK(colored.interactive_session);
    CHECK(colored.cursor_control);
    CHECK(colored.erase_line);
    CHECK(colored.sgr_attributes);
    CHECK(colored.color);

    const auto no_color = octopus::makeTerminalCapabilities(true, true, "xterm-256color",
                                                            std::string_view{"1"}, true, 80);
    CHECK(no_color.cursor_control);
    CHECK(no_color.sgr_attributes);
    CHECK_FALSE(no_color.color);

    const auto empty_no_color = octopus::makeTerminalCapabilities(true, true, "xterm-256color",
                                                                  std::string_view{}, true, 80);
    CHECK(empty_no_color.color);

    const auto adaptive_background =
        octopus::makeTerminalCapabilities(true, true, "xterm-256color", std::nullopt, true, 80,
                                          true, octopus::TerminalRgb{16, 32, 48});
    CHECK(adaptive_background.response_background == octopus::TerminalRgb{30, 45, 60});
    CHECK(adaptive_background.terminal_background == octopus::TerminalRgb{16, 32, 48});
    CHECK(adaptive_background.truecolor);

    const auto background_with_no_color =
        octopus::makeTerminalCapabilities(true, true, "xterm-256color", std::string_view{"1"}, true,
                                          80, true, octopus::TerminalRgb{16, 32, 48});
    CHECK_FALSE(background_with_no_color.response_background.has_value());
    CHECK_FALSE(background_with_no_color.terminal_background.has_value());
    CHECK_FALSE(background_with_no_color.truecolor);
}

TEST_CASE("terminal capability policy degrades dumb and widthless terminals",
          "[terminal-renderer]") {
    const auto dumb = octopus::makeTerminalCapabilities(true, true, "dumb", std::nullopt, true, 80);
    CHECK(dumb.interactive_session);
    CHECK_FALSE(dumb.cursor_control);
    CHECK_FALSE(dumb.sgr_attributes);

    const auto widthless =
        octopus::makeTerminalCapabilities(true, true, "xterm", std::nullopt, true, std::nullopt);
    CHECK(widthless.cursor_control);
    CHECK_FALSE(widthless.columns.has_value());

    const auto missing_term =
        octopus::makeTerminalCapabilities(true, true, "", std::nullopt, true, 80);
    CHECK(missing_term.interactive_session);
    CHECK_FALSE(missing_term.cursor_control);

    const auto zero_width =
        octopus::makeTerminalCapabilities(true, true, "xterm", std::nullopt, true, 0);
    CHECK_FALSE(zero_width.columns.has_value());

    const auto redirected =
        octopus::makeTerminalCapabilities(true, false, "xterm", std::nullopt, true, 80);
    CHECK_FALSE(redirected.interactive_session);
    CHECK_FALSE(redirected.cursor_control);
}

TEST_CASE("terminal width query reads a pseudo-terminal size", "[terminal-renderer]") {
    ScopedFd terminal(posix_openpt(O_RDWR | O_NOCTTY));
    REQUIRE(terminal.get() >= 0);
    REQUIRE(grantpt(terminal.get()) == 0);
    REQUIRE(unlockpt(terminal.get()) == 0);
    winsize size{};
    size.ws_row = 24;
    size.ws_col = 5;
    REQUIRE(ioctl(terminal.get(), TIOCSWINSZ, &size) == 0);

    CHECK(octopus::queryTerminalWidth(terminal.get()) == std::size_t{5});
}

TEST_CASE("terminal background query reads OSC 11 and restores terminal mode",
          "[terminal-renderer][pty]") {
    ScopedFd master(posix_openpt(O_RDWR | O_NOCTTY));
    REQUIRE(master.get() >= 0);
    REQUIRE(grantpt(master.get()) == 0);
    REQUIRE(unlockpt(master.get()) == 0);
    const char *slave_name = ptsname(master.get());
    REQUIRE(slave_name != nullptr);
    ScopedFd slave(open(slave_name, O_RDWR | O_NOCTTY));
    REQUIRE(slave.get() >= 0);

    termios before{};
    REQUIRE(tcgetattr(slave.get(), &before) == 0);
    bool saw_query = false;
    std::thread responder([&] {
        std::array<char, 32> bytes{};
        const ssize_t count = read(master.get(), bytes.data(), bytes.size());
        if (count > 0 && std::string_view(bytes.data(), static_cast<std::size_t>(count))
                                 .find("\x1b]11;?\x1b\\") != std::string_view::npos) {
            saw_query = true;
            constexpr std::string_view response = "\x1b]11;rgb:1010/2020/3030\x1b\\";
            write(master.get(), response.data(), response.size());
        }
    });

    const auto background = octopus::queryTerminalBackground(slave.get(), slave.get());
    responder.join();

    termios after{};
    REQUIRE(tcgetattr(slave.get(), &after) == 0);
    CHECK(saw_query);
    CHECK(background == octopus::TerminalRgb{16, 32, 48});
    CHECK(after.c_lflag == before.c_lflag);
    CHECK(after.c_cc[VMIN] == before.c_cc[VMIN]);
    CHECK(after.c_cc[VTIME] == before.c_cc[VTIME]);
}

TEST_CASE("terminal sanitizer normalizes lines and removes unsafe controls",
          "[terminal-renderer]") {
    const std::string input = "ok\r\nnext\rline\t\x1b]52;c;secret\a\x7f"
                              "\xC2\x85"
                              " bad\xC3X fim";

    CHECK(octopus::sanitizeTerminalText(input) ==
          "ok\nnext\nline\t]52;c;secret bad\xEF\xBF\xBDX fim");
}

TEST_CASE("terminal response background contrasts with dark and light themes",
          "[terminal-renderer]") {
    const auto background =
        octopus::parseTerminalBackgroundResponse("\x1b]11;rgb:1010/2020/3030\x1b\\");

    REQUIRE(background.has_value());
    CHECK(*background == octopus::TerminalRgb{16, 32, 48});
    CHECK(octopus::deriveResponseBackground(*background) == octopus::TerminalRgb{30, 45, 60});
    CHECK(octopus::deriveResponseBackground({240, 224, 208}) ==
          octopus::TerminalRgb{226, 211, 196});
    CHECK(octopus::deriveResponseBackground({0, 0, 0}) == octopus::TerminalRgb{15, 15, 15});
    CHECK(octopus::deriveResponseBackground({255, 255, 255}) ==
          octopus::TerminalRgb{240, 240, 240});

    CHECK(octopus::parseTerminalBackgroundResponse("noise\x1b]11;#102030\a") ==
          octopus::TerminalRgb{16, 32, 48});
    CHECK_FALSE(octopus::parseTerminalBackgroundResponse("\x1b]11;rgb:bad\x1b\\").has_value());
}

TEST_CASE("duration formatting has fixed singular and minute boundaries", "[terminal-renderer]") {
    using namespace std::chrono_literals;
    CHECK(octopus::formatElapsed(0ms) == "1 second");
    CHECK(octopus::formatElapsed(1s) == "1 second");
    CHECK(octopus::formatElapsed(2s) == "2 seconds");
    CHECK(octopus::formatElapsed(59s) == "59 seconds");
    CHECK(octopus::formatElapsed(60s) == "1 minute");
    CHECK(octopus::formatElapsed(61s) == "1 minute 1 second");
    CHECK(octopus::formatElapsed(120s) == "2 minutes");
    CHECK(octopus::formatElapsed(121s) == "2 minutes 1 second");
}

TEST_CASE("activity replaces thinking and clears idempotently", "[terminal-renderer]") {
    using namespace std::chrono_literals;
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities(),
                                         [] { return std::optional<std::size_t>{80}; });

    renderer.showThinking();
    renderer.finishThinking(12s);
    renderer.clearActivity();

    CHECK(buffer.text == "\r\x1b[2KThinking...\x1b[0m\r\x1b[2KThought for 12 "
                         "seconds.\x1b[0m\n");
}

TEST_CASE("activity is suppressed without safe cursor control or width", "[terminal-renderer]") {
    using namespace std::chrono_literals;
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    auto capabilities = enhancedCapabilities();
    capabilities.cursor_control = false;
    octopus::TranscriptRenderer plain_renderer(out, capabilities);
    plain_renderer.showThinking();
    plain_renderer.finishThinking(2s);

    capabilities.cursor_control = true;
    capabilities.columns.reset();
    octopus::TranscriptRenderer widthless_renderer(out, capabilities);
    widthless_renderer.showThinking();
    widthless_renderer.clearActivity();

    CHECK(buffer.text.empty());
}

TEST_CASE("activity destructor restores a live transient line", "[terminal-renderer]") {
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    {
        octopus::TranscriptRenderer renderer(out, enhancedCapabilities());
        renderer.showThinking();
    }

    CHECK(buffer.text == "\r\x1b[2KThinking...\x1b[0m\r\x1b[2K\x1b[0m");
}

TEST_CASE("animated spinner advances and disappears without a duration label",
          "[terminal-renderer]") {
    using namespace std::chrono_literals;
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities(), {}, 1ms);

    renderer.startSpinner();
    std::this_thread::sleep_for(8ms);
    renderer.stopSpinner();

    CHECK(buffer.text.find("Thinking") == std::string::npos);
    CHECK(buffer.text.find("Thought for") == std::string::npos);
    CHECK(buffer.text.find("\xE2\xA0\x8B") != std::string::npos);
    CHECK(buffer.text.find("\xE2\xA0\x99") != std::string::npos);
    const std::string clear = "\r\x1b[2K\x1b[0m";
    REQUIRE(buffer.text.size() >= clear.size());
    CHECK(buffer.text.compare(buffer.text.size() - clear.size(), clear.size(), clear) == 0);
}

TEST_CASE("Markdown adapter owns semantic content for completed documents", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("# Heading\n\nAn *emphasis* and **strong** with `code` and "
                               "[site](https://example.com).\n\n- first\n- second\n\n> quote\n\n"
                               "```cpp\nint main() {}\n```\n");

    REQUIRE(document.has_value());
    const std::string plain =
        octopus::encodeTerminalDocument(*document, octopus::TerminalEncodingPolicy{false, false});
    CHECK(plain.find("Heading") != std::string::npos);
    CHECK(plain.find("An emphasis and strong with code and site "
                     "(https://example.com).") != std::string::npos);
    CHECK(plain.find("- first\n- second") != std::string::npos);
    CHECK(plain.find("│ quote") != std::string::npos);
    CHECK(plain.find("int main() {}") != std::string::npos);
}

TEST_CASE("Markdown extensions stay safe and raw HTML remains literal", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("- [x] done\n\n~~old~~ <b>literal</b> &#27;safe");

    REQUIRE(document.has_value());
    const std::string encoded =
        octopus::encodeTerminalDocument(*document, octopus::TerminalEncodingPolicy{true, false});
    CHECK(encoded.find("- [x] done") != std::string::npos);
    CHECK(encoded.find("<b>literal</b>") != std::string::npos);
    CHECK(encoded.find("safe") != std::string::npos);
    CHECK(encoded.find('\x1b') != std::string::npos);
    CHECK(encoded.find("\x1b[9mold\x1b[0m") != std::string::npos);
    CHECK(encoded.find("\x1b\x1b") == std::string::npos);
}

TEST_CASE("Markdown response is encoded and committed in one write", "[terminal-renderer]") {
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities());

    renderer.renderAssistant("# Heading\n\nFirst paragraph.\n\nSecond paragraph.");

    CHECK(buffer.writes == 1);
    CHECK(buffer.flushes == 1);
    const std::string response_start = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n\x1b[48;2;30;36;44m";
    CHECK(buffer.text.compare(0, response_start.size(), response_start) == 0);
    CHECK(buffer.text.find("\x1b[1;36;48;2;30;36;44mHeading\x1b[0m") != std::string::npos);
    CHECK(buffer.text.find("First paragraph.") != std::string::npos);
    CHECK(buffer.text.find("Second paragraph.") != std::string::npos);
    CHECK(buffer.text.find("\n\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n") != std::string::npos);
    CHECK(buffer.text.find("\x1b[K\x1b[0m") != std::string::npos);
}

TEST_CASE("NO_COLOR preserves semantic attributes but removes color", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("# Heading\n\n**Strong**");
    REQUIRE(document.has_value());

    const std::string colored =
        octopus::encodeTerminalDocument(*document, octopus::TerminalEncodingPolicy{true, true});
    const std::string no_color =
        octopus::encodeTerminalDocument(*document, octopus::TerminalEncodingPolicy{true, false});

    CHECK(colored.find("\x1b[1;36mHeading") != std::string::npos);
    CHECK(no_color.find("\x1b[1mHeading") != std::string::npos);
    CHECK(no_color.find("36") == std::string::npos);
    CHECK(no_color.find("\x1b[1mStrong") != std::string::npos);
}

TEST_CASE("response background is reset when line erase is unavailable", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("plain");
    REQUIRE(document.has_value());

    const std::string encoded = octopus::encodeTerminalDocument(
        *document,
        octopus::TerminalEncodingPolicy{true, true, octopus::TerminalRgb{16, 24, 32}, true, false});

    CHECK(encoded == "\x1b[48;2;16;24;32mplain\x1b[0m");
    CHECK(encoded.find("\x1b[K") == std::string::npos);
}

TEST_CASE("indexed response background differs from the terminal background",
          "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("plain");
    REQUIRE(document.has_value());
    const octopus::TerminalRgb dark_blue_background{0, 0, 95};

    const std::string dark_blue = octopus::encodeTerminalDocument(
        *document, octopus::TerminalEncodingPolicy{
                       true, true, octopus::deriveResponseBackground(dark_blue_background), false,
                       true, dark_blue_background});
    CHECK(dark_blue == "\x1b[48;5;18mplain\x1b[K\x1b[0m");

    const octopus::TerminalRgb saturated_red_background{255, 0, 0};
    const std::string saturated_red = octopus::encodeTerminalDocument(
        *document, octopus::TerminalEncodingPolicy{
                       true, true, octopus::deriveResponseBackground(saturated_red_background),
                       false, true, saturated_red_background});
    CHECK(saturated_red == "\x1b[48;5;197mplain\x1b[K\x1b[0m");

    const octopus::TerminalRgb white_background{255, 255, 255};
    const std::string white = octopus::encodeTerminalDocument(
        *document, octopus::TerminalEncodingPolicy{
                       true, true, octopus::deriveResponseBackground(white_background), false, true,
                       white_background});
    CHECK(white == "\x1b[48;5;255mplain\x1b[K\x1b[0m");
}

TEST_CASE("plain response preserves sanitized Markdown without chrome", "[terminal-renderer]") {
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, {});

    renderer.showThinking();
    renderer.renderAssistant("# Raw\r\n\x1b[31mtext");

    CHECK(buffer.writes == 1);
    CHECK(buffer.text == "# Raw\n[31mtext\n\n");
    CHECK(buffer.text.find('\x1b') == std::string::npos);
}

TEST_CASE("Markdown tables preserve rows, alignment and inline formatting", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("| Animal | Count |\n| :--- | ---: |\n| **Gato** | 12 |\n"
                               "| cão | 3 |\n");
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain == "| Animal | Count |\n|--------|-------|\n"
                   "| Gato   |    12 |\n| cão    |     3 |");
    const auto styled = octopus::encodeTerminalDocument(*document, {true, false});
    CHECK(styled.find("\x1b[1mGato\x1b[0m") != std::string::npos);
}

TEST_CASE("Markdown decodes named entities in content and link destinations",
          "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("&copy; &NotEqualTilde; &CounterClockwiseContourIntegral; "
                               "&unrecognized; [site](https://example.com/?a=1&amp;b=2)");
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain.find("© ≂̸ ∳ &unrecognized;") != std::string::npos);
    CHECK(plain.find("https://example.com/?a=1&b=2") != std::string::npos);
}

TEST_CASE("Markdown links are underlined without requiring color", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("[link](https://example.com)");
    REQUIRE(document.has_value());
    const auto styled = octopus::encodeTerminalDocument(*document, {true, false});
    CHECK(styled.find("\x1b[4mlink") != std::string::npos);
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain == "link (https://example.com)");
}

TEST_CASE("wide tables retain their rows in narrow terminals", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("| Long heading | Amount |\n| --- | ---: |\n| Dog | 10 |\n", 12);
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain == "| Long heading | Amount |\n|---|---|\n| Dog | 10 |");
}

TEST_CASE("tables retain list nesting and quote prefixes", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("- item\n\n  | a | b |\n  | --- | --- |\n  | x | y |\n");
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain.find("  | a | b |\n  |---|---|\n  | x | y |") != std::string::npos);
    const auto quote = octopus::parseMarkdown("> | abc | x |\n> | --- | --- |\n> | d | e |\n", 12);
    REQUIRE(quote.has_value());
    const auto quoted = octopus::encodeTerminalDocument(*quote, {false, false});
    CHECK(quoted.find("│ | d | e |") != std::string::npos);
}

TEST_CASE("excessive table expansion falls back to raw Markdown", "[terminal-renderer]") {
    std::string markdown;
    for (int i = 0; i < 100; ++i)
        markdown += "| h ";
    markdown += "|\n";
    for (int i = 0; i < 100; ++i)
        markdown += "| --- ";
    markdown += "|\n";
    for (int i = 0; i < 200; ++i) {
        for (int j = 0; j < 100; ++j)
            markdown += "| x ";
        markdown += "|\n";
    }
    CHECK_FALSE(octopus::parseMarkdown(markdown).has_value());
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities());
    renderer.renderAssistant(markdown);
    CHECK(buffer.text.find(markdown.substr(0, 100)) != std::string::npos);
}

TEST_CASE("tables support escaped delimiters, empty cells and multiple blocks",
          "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("| Left | Mid | Right |\n| :--- | :---: | ---: |\n"
                               "| a\\|b | | 9 |\n\nText\n\n| Wide |\n| --- |\n| 猫 |\n");
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain.find("| a|b  |     |     9 |") != std::string::npos);
    CHECK(plain.find("Text\n\n| Wide |\n|------|\n| 猫   |") != std::string::npos);
}

TEST_CASE("named entities cannot inject terminal control characters", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("&NewLine;&Tab;&#27; safe &bogus;");
    REQUIRE(document.has_value());
    const auto encoded = octopus::encodeTerminalDocument(*document, {true, false});
    CHECK(encoded.find('\x1b') == std::string::npos);
    CHECK(encoded.find("safe &bogus;") != std::string::npos);
}

TEST_CASE("quote bars continue across hard and terminal-width line breaks", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("> First line  \n> Second line\n\n> **abcdefghijk**", 8);
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain.find("│ First ") != std::string::npos);
    CHECK(plain.find("\n│ line") != std::string::npos);
    CHECK(plain.find("│ abcdef\n│ ghijk") != std::string::npos);
    const auto styled = octopus::encodeTerminalDocument(*document, {true, false});
    CHECK(styled.find("\x1b[1mabcdef\x1b[0m") != std::string::npos);
}

TEST_CASE("quote bars degrade to ASCII without UTF-8", "[terminal-renderer]") {
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    auto capabilities = enhancedCapabilities();
    capabilities.utf8 = false;
    octopus::TranscriptRenderer renderer(out, capabilities);
    renderer.renderAssistant("> hello");
    CHECK(buffer.text.find("| hello") != std::string::npos);
    CHECK(buffer.text.find("│") == std::string::npos);
}

TEST_CASE("nested quotes retain bars across Unicode and code lines", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("> > 猫猫猫\n> >\n> > ```\n> > one\n> > two\n> > ```", 7);
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain.find("││ 猫猫\n││ 猫") != std::string::npos);
    CHECK(plain.find("││ one\n││ two") != std::string::npos);
}

TEST_CASE("blank lines between quoted paragraphs retain their bars", "[terminal-renderer]") {
    const auto document =
        octopus::parseMarkdown("> First paragraph.\n>\n> Second paragraph.\n\nOutside.\n");
    REQUIRE(document.has_value());
    const auto plain = octopus::encodeTerminalDocument(*document, {false, false});
    CHECK(plain == "│ First paragraph.\n│\n│ Second paragraph.\n\nOutside.");
    const auto ascii = octopus::parseMarkdown("> First.\n>\n> Second.\n", std::nullopt, false);
    REQUIRE(ascii.has_value());
    CHECK(octopus::encodeTerminalDocument(*ascii, {false, false}) == "| First.\n|\n| Second.");
}

TEST_CASE("Markdown thematic breaks fill the available terminal width", "[terminal-renderer]") {
    const auto document = octopus::parseMarkdown("Before\n\n---\n\nAfter", 8);
    REQUIRE(document.has_value());
    CHECK(octopus::encodeTerminalDocument(*document, {false, false}) ==
          "Before\n\n────────\n\nAfter");

    const auto ascii = octopus::parseMarkdown("---", 5, false);
    REQUIRE(ascii.has_value());
    CHECK(octopus::encodeTerminalDocument(*ascii, {false, false}) == "-----");

    const auto quote = octopus::parseMarkdown("> ---", 8);
    REQUIRE(quote.has_value());
    CHECK(octopus::encodeTerminalDocument(*quote, {false, false}) == "│ ──────");

    const auto narrow = octopus::parseMarkdown("> ---", 1);
    REQUIRE(narrow.has_value());
    CHECK(octopus::encodeTerminalDocument(*narrow, {false, false}) == "│ ─");
}

TEST_CASE("thematic breaks remain raw in redirected output", "[terminal-renderer]") {
    RecordingBuffer buffer;
    std::ostream out(&buffer);
    octopus::TranscriptRenderer renderer(out, {});
    renderer.renderAssistant("Before\n\n---\n\nAfter");
    CHECK(buffer.text == "Before\n\n---\n\nAfter\n\n");
}

TEST_CASE("thematic break width is bounded and list indentation is preserved",
          "[terminal-renderer]") {
    const auto no_width = octopus::parseMarkdown("---");
    REQUIRE(no_width.has_value());
    CHECK(octopus::encodeTerminalDocument(*no_width, {false, false}) ==
          "────────────────────────────────────────");

    const auto list = octopus::parseMarkdown("- item\n\n  ---\n", 8);
    REQUIRE(list.has_value());
    const auto plain = octopus::encodeTerminalDocument(*list, {false, false});
    CHECK(plain.find("  ──────") != std::string::npos);
}

TEST_CASE("spinner accepts sanitized transient tool labels and clears on response") {
    std::ostringstream output;
    octopus::TerminalCapabilities capabilities;
    capabilities.interactive_session = true;
    capabilities.cursor_control = true;
    capabilities.erase_line = true;
    capabilities.utf8 = true;
    capabilities.columns = 30;
    octopus::TranscriptRenderer renderer(output, capabilities, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running\ncommand\x1b[31m");
    CHECK(output.str().find("Running command") != std::string::npos);
    CHECK(output.str().find("\x1b[31m") == std::string::npos);
    renderer.updateActivity("Exit 2. 0ms");
    CHECK(output.str().find("Exit 2. 0ms") != std::string::npos);
    renderer.renderAssistant("done");
    CHECK(output.str().find("done") != std::string::npos);
    std::ostringstream redirected;
    octopus::TranscriptRenderer plain(redirected, {});
    plain.startSpinner();
    plain.updateActivity("hidden");
    CHECK(redirected.str().empty());
}

TEST_CASE("spinner clips multibyte labels at terminal cell boundaries") {
    std::ostringstream output;
    auto capabilities = enhancedCapabilities();
    capabilities.columns = 30;
    octopus::TranscriptRenderer renderer(output, capabilities, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity(std::string(20, 'x') + "界界界界");
    renderer.stopSpinner();
    CHECK(output.str().find("...") != std::string::npos);
    CHECK(output.str().find("界") != std::string::npos);
    CHECK(octopus::sanitizeTerminalText(output.str()).find("\xef\xbf\xbd") == std::string::npos);
}

TEST_CASE("activity details are bounded sanitized and cleared at completion") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 60};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::milliseconds{10});
    renderer.startSpinner();
    renderer.updateActivity("Running example");
    renderer.updateActivityDetail("stdout", "discarded\n" + std::string(5000, 'x') +
                                                "\nline one\nline two\x1b[31m\n");
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    renderer.finishActivity("Done. 1ms", false);
    renderer.stopSpinner();
    CHECK(out.str().find("stdout") != std::string::npos);
    CHECK(out.str().find("discarded") == std::string::npos);
    CHECK(out.str().find("line two") != std::string::npos);
    CHECK(out.str().find("\x1b[31mline") == std::string::npos);
    CHECK(out.str().find("Done. 1ms") != std::string::npos);
}

TEST_CASE("activity abandons multiline cursor movement after resize") {
    std::ostringstream out;
    std::atomic<std::size_t> width{60};
    octopus::TerminalCapabilities caps{true, true, true, true, false, false, 60};
    octopus::TranscriptRenderer renderer(
        out, caps, [&] { return width.load(); }, std::chrono::milliseconds{10});
    renderer.startSpinner();
    renderer.updateActivity("Running example");
    renderer.updateActivityDetail("stderr", "before resize");
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    width = 40;
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    renderer.finishActivity("Error. 5ms", true);
    renderer.stopSpinner();
    const auto text = out.str();
    const auto area = text.find("--- output ---");
    REQUIRE(area != std::string::npos);
    const auto fallback = text.find("\n\r\x1b[2K\x1b[2m", area + 1);
    REQUIRE(fallback != std::string::npos);
    CHECK(text.find("\x1b[1A", fallback) == std::string::npos);
    CHECK(text.find("Error. 5ms", fallback) != std::string::npos);
}

TEST_CASE("activity output updates do not wait for a slow terminal") {
    struct SlowBuffer : std::streambuf {
        std::mutex mutex;
        std::condition_variable changed;
        bool block = false, entered = false, release = false;

        std::streamsize xsputn(const char *, std::streamsize count) override {
            std::unique_lock<std::mutex> lock(mutex);
            if (block) {
                entered = true;
                changed.notify_all();
                changed.wait(lock, [&] { return release; });
            }
            return count;
        }
    } buffer;

    std::ostream out(&buffer);
    octopus::TerminalCapabilities caps{true, true, true, true, false, false, 60};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::milliseconds{10});
    renderer.startSpinner();
    {
        std::lock_guard<std::mutex> lock(buffer.mutex);
        buffer.block = true;
    }
    bool blocked;
    {
        std::unique_lock<std::mutex> lock(buffer.mutex);
        blocked =
            buffer.changed.wait_for(lock, std::chrono::seconds{2}, [&] { return buffer.entered; });
    }
    auto update = std::async(std::launch::async,
                             [&] { renderer.updateActivityDetail("stdout", "live output"); });
    const auto status = update.wait_for(std::chrono::milliseconds{200});
    {
        std::lock_guard<std::mutex> lock(buffer.mutex);
        buffer.release = true;
    }
    buffer.changed.notify_all();
    update.wait();
    renderer.stopSpinner();
    CHECK(blocked);
    CHECK(status == std::future_status::ready);
}

TEST_CASE("tool error remains readable without terminal colors") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, false, false, 80};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.finishActivity("23ms, error.", true);
    renderer.stopSpinner();
    CHECK(out.str().find("* Running command     23ms, error.") != std::string::npos);
    CHECK(out.str().find("\x1b[31m") == std::string::npos);
}

TEST_CASE("tool error colors the complete command line and resets styling") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 80};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.finishActivity("23ms, error.", true);
    renderer.renderAssistant("answer");
    CHECK(out.str().find("\x1b[31m* Running command     23ms, error.\x1b[0m\n") !=
          std::string::npos);
    CHECK(out.str().find("answer") != std::string::npos);
}

TEST_CASE("tool activity uses the response background for live details and completion") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 60};
    caps.truecolor = true;
    caps.response_background = octopus::TerminalRgb{16, 24, 32};
    caps.terminal_foreground = octopus::TerminalRgb{220, 180, 140};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::milliseconds{10});
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.updateActivityDetail("stdout", "live output");
    std::this_thread::sleep_for(std::chrono::milliseconds{50});
    renderer.finishActivity("23ms.", false);
    renderer.renderAssistant("answer");
    const auto text = out.str();
    const std::string bg = "\x1b[48;2;16;24;32m";
    CHECK(text.find(bg + "\x1b[38;2;118;102;86m* Running command\x1b[K\x1b[0m") !=
          std::string::npos);
    CHECK(text.find(bg + "\x1b[38;2;118;102;86mstdout: live output\x1b[K\x1b[0m") !=
          std::string::npos);
    CHECK(text.find(bg + "\x1b[38;2;118;102;86m* Running command     23ms.\x1b[K\x1b[0m") !=
          std::string::npos);
    CHECK(text.find(bg + "answer\x1b[K\x1b[0m") != std::string::npos);
}

TEST_CASE("tool error wraps with response background and red foreground on every row") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 20};
    caps.truecolor = true;
    caps.response_background = octopus::TerminalRgb{16, 24, 32};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running command with a long target");
    renderer.finishActivity("7ms, error.", true);
    renderer.stopSpinner();
    const auto text = out.str();
    const std::string prefix = "\x1b[48;2;16;24;32m\x1b[31m";
    const auto first = text.find(prefix + "* Running");
    REQUIRE(first != std::string::npos);
    const auto next = text.find("\x1b[K\x1b[0m\n" + prefix, first);
    CHECK(next != std::string::npos);
    CHECK(text.find("error.\x1b[K\x1b[0m", first) != std::string::npos);
}

TEST_CASE("tool background follows indexed and disabled color policy") {
    for (const bool color : {true, false}) {
        std::ostringstream out;
        octopus::TerminalCapabilities caps{true, true, true, true, color, false, 80};
        caps.response_background = octopus::deriveResponseBackground({0, 0, 95});
        caps.terminal_background = octopus::TerminalRgb{0, 0, 95};
        octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
        renderer.startSpinner();
        renderer.updateActivity("Running command");
        renderer.finishActivity("3ms, error.", true);
        renderer.stopSpinner();
        if (color) {
            CHECK(out.str().find("\x1b[48;5;18m\x1b[31m* Running command") != std::string::npos);
        } else {
            CHECK(out.str().find("\x1b[48;") == std::string::npos);
            CHECK(out.str().find("\x1b[31m") == std::string::npos);
            CHECK(out.str().find("\x1b[38;") == std::string::npos);
        }
    }
}

TEST_CASE("tool labels use a muted theme foreground in truecolor") {
    for (bool light : {false, true}) {
        std::ostringstream out;
        octopus::TerminalCapabilities caps{true, true, true, true, true, false, 80};
        caps.truecolor = true;
        caps.terminal_foreground =
            light ? octopus::TerminalRgb{40, 60, 80} : octopus::TerminalRgb{220, 180, 140};
        caps.response_background =
            light ? octopus::TerminalRgb{240, 230, 220} : octopus::TerminalRgb{20, 30, 40};
        octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
        renderer.startSpinner();
        renderer.updateActivity("Running command");
        renderer.finishActivity("23ms.", false);
        renderer.stopSpinner();
        const auto foreground = light ? "\x1b[38;2;140;145;150m" : "\x1b[38;2;120;105;90m";
        const auto text = out.str();
        CHECK(text.find(std::string(foreground) + "* Running command\x1b[K") != std::string::npos);
        CHECK(text.find(std::string(foreground) + "* Running command     23ms.\x1b[K") !=
              std::string::npos);
    }
}

TEST_CASE("tool labels support indexed color and retain red errors") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 80};
    caps.terminal_foreground = octopus::TerminalRgb{220, 180, 140};
    caps.response_background = octopus::TerminalRgb{20, 30, 40};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.finishActivity("23ms, error.", true);
    renderer.stopSpinner();
    CHECK(out.str().find("\x1b[38;5;95m* Running command") != std::string::npos);
    CHECK(out.str().find("\x1b[31m* Running command     23ms, error.") != std::string::npos);
}

TEST_CASE("terminal parses the reported default foreground") {
    CHECK(octopus::parseTerminalForegroundResponse("\x1b]10;rgb:dcdc/b4b4/8c8c\x1b\\") ==
          octopus::TerminalRgb{220, 180, 140});
    CHECK_FALSE(octopus::parseTerminalForegroundResponse("\x1b]11;rgb:ffff/ffff/ffff\x1b\\"));
}

TEST_CASE("terminal color query reads foreground and background with one deadline",
          "[terminal-renderer][pty]") {
    ScopedFd master(posix_openpt(O_RDWR | O_NOCTTY));
    REQUIRE(master.get() >= 0);
    REQUIRE(grantpt(master.get()) == 0);
    REQUIRE(unlockpt(master.get()) == 0);
    const char *name = ptsname(master.get());
    REQUIRE(name != nullptr);
    ScopedFd slave(open(name, O_RDWR | O_NOCTTY));
    REQUIRE(slave.get() >= 0);
    bool saw_both = false;
    std::thread responder([&] {
        std::array<char, 64> bytes{};
        const auto count = read(master.get(), bytes.data(), bytes.size());
        if (count > 0) {
            const std::string_view query(bytes.data(), static_cast<std::size_t>(count));
            saw_both = query.find("\x1b]10;?\x1b\\") != std::string::npos &&
                       query.find("\x1b]11;?\x1b\\") != std::string::npos;
            constexpr std::string_view reply =
                "\x1b]11;rgb:1414/1e1e/2828\x1b\\\x1b]10;rgb:dcdc/b4b4/8c8c\x1b\\";
            write(master.get(), reply.data(), reply.size());
        }
    });
    const auto colors = octopus::queryTerminalColors(slave.get(), slave.get());
    responder.join();
    CHECK(saw_both);
    CHECK(colors.foreground == octopus::TerminalRgb{220, 180, 140});
    CHECK(colors.background == octopus::TerminalRgb{20, 30, 40});
}

TEST_CASE("terminal colors restore terminal mode before propagating an interrupt",
          "[terminal-renderer][pty]") {
    ScopedFd master(posix_openpt(O_RDWR | O_NOCTTY));
    REQUIRE(master.get() >= 0);
    REQUIRE(grantpt(master.get()) == 0);
    REQUIRE(unlockpt(master.get()) == 0);
    const char *name = ptsname(master.get());
    REQUIRE(name != nullptr);
    ScopedFd slave(open(name, O_RDWR | O_NOCTTY));
    REQUIRE(slave.get() >= 0);
    termios original{};
    REQUIRE(tcgetattr(slave.get(), &original) == 0);
    original.c_lflag |= ICANON | ECHO;
    REQUIRE(tcsetattr(slave.get(), TCSANOW, &original) == 0);

    const pid_t child = fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        std::signal(SIGINT, SIG_DFL);
        octopus::queryTerminalColors(slave.get(), slave.get());
        _exit(0);
    }

    pollfd output{master.get(), POLLIN, 0};
    const int ready = poll(&output, 1, 1000);
    const int signal_sent = kill(child, SIGINT);
    int status = 0;
    const pid_t waited = waitpid(child, &status, 0);
    REQUIRE(ready == 1);
    REQUIRE(signal_sent == 0);
    REQUIRE(waited == child);
    REQUIRE(WIFSIGNALED(status));
    CHECK(WTERMSIG(status) == SIGINT);
    termios restored{};
    REQUIRE(tcgetattr(slave.get(), &restored) == 0);
    CHECK(restored.c_lflag == original.c_lflag);
    CHECK(restored.c_cc[VMIN] == original.c_cc[VMIN]);
    CHECK(restored.c_cc[VTIME] == original.c_cc[VTIME]);
}

TEST_CASE("tool to assistant separator uses the response background") {
    for (bool indexed : {false, true}) {
        std::ostringstream out;
        octopus::TerminalCapabilities caps{true, true, true, true, true, false, 80};
        caps.truecolor = !indexed;
        caps.terminal_background = octopus::TerminalRgb{0, 0, 95};
        caps.response_background = octopus::deriveResponseBackground(*caps.terminal_background);
        octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
        renderer.startSpinner();
        renderer.updateActivity("Running command");
        renderer.finishActivity("23ms.", false);
        renderer.renderAssistant("answer");
        const std::string bg = indexed ? "\x1b[48;5;18m" : "\x1b[48;2;15;15;105m";
        CHECK(out.str().find(bg + "\x1b[K\x1b[0m\n" + bg + "answer") != std::string::npos);
    }
}

TEST_CASE("terminal color query preserves already pending user input", "[terminal-renderer][pty]") {
    ScopedFd master(posix_openpt(O_RDWR | O_NOCTTY));
    REQUIRE(master.get() >= 0);
    REQUIRE(grantpt(master.get()) == 0);
    REQUIRE(unlockpt(master.get()) == 0);
    const char *name = ptsname(master.get());
    REQUIRE(name != nullptr);
    ScopedFd slave(open(name, O_RDWR | O_NOCTTY));
    REQUIRE(slave.get() >= 0);
    constexpr std::string_view input = "typed input\n";
    REQUIRE(write(master.get(), input.data(), input.size()) == static_cast<ssize_t>(input.size()));
    pollfd pending{slave.get(), POLLIN, 0};
    REQUIRE(poll(&pending, 1, 1000) == 1);
    const auto colors = octopus::queryTerminalColors(slave.get(), slave.get());
    CHECK_FALSE(colors.foreground);
    CHECK_FALSE(colors.background);
    pending.revents = 0;
    REQUIRE(poll(&pending, 1, 100) == 1);
    std::array<char, 32> bytes{};
    const auto count = read(slave.get(), bytes.data(), bytes.size());
    REQUIRE(count == static_cast<ssize_t>(input.size()));
    CHECK(std::string_view(bytes.data(), static_cast<std::size_t>(count)) == input);
}

TEST_CASE("tool durations switch to decimal seconds only above one second") {
    using namespace std::chrono_literals;
    CHECK(octopus::formatToolDuration(0ms) == "0ms");
    CHECK(octopus::formatToolDuration(999ms) == "999ms");
    CHECK(octopus::formatToolDuration(1000ms) == "1000ms");
    CHECK(octopus::formatToolDuration(1000ms + 100us) == "1.0s");
    CHECK(octopus::formatToolDuration(1049ms + 900us) == "1.0s");
    CHECK(octopus::formatToolDuration(1050ms) == "1.1s");
    CHECK(octopus::formatToolDuration(1234ms) == "1.2s");
    CHECK(octopus::formatToolDuration(1999ms) == "2.0s");
    CHECK(octopus::formatToolDuration(12500ms) == "12.5s");

    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, true, false, 80};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.finishActivity(octopus::formatToolDuration(1234ms) + ", error.", true);
    renderer.stopSpinner();
    CHECK(out.str().find("\x1b[31m* Running command     1.2s, error.\x1b[0m") != std::string::npos);
}

TEST_CASE("activity output joins fragmented lines and UTF-8 safely") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, false, false, 80};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running example");
    renderer.updateActivityDetail("stdout", "hello ");
    renderer.updateActivityDetail("stdout", "world ");
    renderer.updateActivityDetail("stdout", std::string("\xc3", 1));
    renderer.updateActivityDetail("stdout", std::string("\xa9\n", 2));
    renderer.updateActivity("Running example");
    CHECK(out.str().find("stdout: hello world é") != std::string::npos);
    CHECK(out.str().find("\xef\xbf\xbd") == std::string::npos);
    renderer.stopSpinner();
}

TEST_CASE("activity output trims multibyte text at character boundaries") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, true, true, true, false, false, 80};
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.startSpinner();
    renderer.updateActivity("Running example");
    std::string text;
    for (int i = 0; i < 1000; ++i)
        text += "é";
    renderer.updateActivityDetail("stdout", text);
    renderer.updateActivityDetail("stdout", std::string(100, 'x'));
    renderer.updateActivity("Running example");
    CHECK(out.str().find("stdout: é") != std::string::npos);
    CHECK(octopus::sanitizeTerminalText(out.str()).find("\xef\xbf\xbd") == std::string::npos);
    renderer.stopSpinner();
}

TEST_CASE("response background spans approval activity and final empty line") {
    std::ostringstream out;
    auto caps = enhancedCapabilities();
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    const std::string background = "\x1b[48;2;30;36;44m";
    const std::string empty_row = background + "\x1b[K\x1b[0m\n";
    renderer.beginTurn();
    renderer.startSpinner();
    renderer.beginApproval();
    out << "approval\n";
    renderer.startSpinner();
    renderer.updateActivity("Running command");
    renderer.finishActivity("1ms.", false);
    renderer.beginApproval();
    out << "approval again\n";
    renderer.startSpinner();
    renderer.updateActivity("Running again");
    renderer.finishActivity("1ms.", false);
    renderer.renderAssistant("answer");
    renderer.finishTurn();
    const auto text = out.str();
    CHECK(text.find("approval\n") < text.find("Running command"));
    CHECK(text.find(empty_row, text.find("approval\n")) < text.find("Running command"));
    CHECK(text.find("1ms.\x1b[K\x1b[0m\n" + empty_row + "approval again") != std::string::npos);
    CHECK(text.find("answer\x1b[K\x1b[0m\n" + empty_row) != std::string::npos);
}

TEST_CASE("first response starts with a background-filled empty row", "[terminal-renderer]") {
    std::ostringstream out;
    auto caps = enhancedCapabilities();
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.beginTurn();
    renderer.renderAssistant("first\nsecond");
    const std::string empty = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n";
    CHECK(out.str().rfind(empty, 0) == 0);
    CHECK(out.str().size() >= empty.size());
    CHECK(out.str().substr(out.str().size() - empty.size()) == empty);
}

TEST_CASE("response margins stay plain when colors are disabled", "[terminal-renderer]") {
    std::ostringstream out;
    octopus::TerminalCapabilities caps{true, false, false, false, false, true, 80};
    octopus::TranscriptRenderer renderer(out, caps);
    renderer.beginTurn();
    renderer.renderAssistant("first\nsecond");
    CHECK(out.str() == "\nfirst\nsecond\n\n");
}

TEST_CASE("first approval begins with a background-filled empty row", "[terminal-renderer]") {
    std::ostringstream out;
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities());
    renderer.beginTurn();
    renderer.beginApproval();
    CHECK(out.str() == "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n");
}

TEST_CASE("interrupted activity closes the response background", "[terminal-renderer]") {
    std::ostringstream out;
    octopus::TranscriptRenderer renderer(out, enhancedCapabilities(), {}, std::chrono::hours{1});
    renderer.beginTurn();
    renderer.startSpinner();
    renderer.updateActivity("Running");
    renderer.finishActivity("1ms.", false);
    renderer.clearActivity();
    renderer.finishInterruptedTurn();
    const std::string empty = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n";
    REQUIRE(out.str().size() >= empty.size());
    CHECK(out.str().substr(out.str().size() - empty.size()) == empty);
}

TEST_CASE("waiting spinner does not create a response margin before content",
          "[terminal-renderer]") {
    std::ostringstream out;
    auto caps = enhancedCapabilities();
    std::atomic<unsigned> width_queries{0};
    octopus::TranscriptRenderer renderer(
        out, caps,
        [&] {
            ++width_queries;
            return std::optional<std::size_t>{80};
        },
        std::chrono::milliseconds{1});
    renderer.beginTurn();
    renderer.startSpinner();
    for (int i = 0; i < 100 && width_queries.load() < 3; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
    renderer.stopSpinner();
    REQUIRE(width_queries.load() >= 3);
    const std::string empty = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n";
    CHECK(out.str().find(empty) == std::string::npos);
    CHECK(out.str().find("⠙") != std::string::npos);
    renderer.renderAssistant("ready");
    CHECK(out.str().find(empty) != std::string::npos);
}

TEST_CASE("first real tool activity begins with the response margin", "[terminal-renderer]") {
    std::ostringstream out;
    auto caps = enhancedCapabilities();
    octopus::TranscriptRenderer renderer(out, caps, {}, std::chrono::hours{1});
    renderer.beginTurn();
    renderer.startSpinner();
    renderer.updateActivity("Searching");
    const std::string empty = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n";
    renderer.finishActivity("2ms.", false);
    renderer.updateActivity("Running");
    renderer.stopSpinner();
    const auto margin = out.str().find(empty);
    const auto content = out.str().find("Searching");
    REQUIRE(margin != std::string::npos);
    REQUIRE(content != std::string::npos);
    CHECK(content > margin);
    CHECK(out.str().find(empty, margin + empty.size()) == std::string::npos);
}

TEST_CASE("unrenderable tool activity does not emit a response margin", "[terminal-renderer]") {
    for (const auto &caps :
         {octopus::TerminalCapabilities{},
          octopus::TerminalCapabilities{true, true, true, true, true, true, 3}}) {
        std::ostringstream out;
        octopus::TranscriptRenderer renderer(out, caps);
        renderer.beginTurn();
        renderer.updateActivity("Searching");
        CHECK(out.str().empty());
    }
}

TEST_CASE("tool activity creates its margin when terminal width becomes usable",
          "[terminal-renderer]") {
    std::ostringstream out;
    auto caps = enhancedCapabilities();
    std::size_t width = 3;
    octopus::TranscriptRenderer renderer(out, caps,
                                         [&] { return std::optional<std::size_t>{width}; });
    renderer.beginTurn();
    renderer.updateActivity("Searching");
    CHECK(out.str().empty());
    width = 80;
    renderer.updateActivity("Searching");
    const std::string empty = "\x1b[48;2;30;36;44m\x1b[K\x1b[0m\n";
    CHECK(out.str().rfind(empty, 0) == 0);
    CHECK(out.str().find("Searching") != std::string::npos);
}
