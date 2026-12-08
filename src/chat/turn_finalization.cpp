#include "turn_finalization.hpp"

#include <algorithm>

namespace octopus::chat {
namespace {

std::string excerpt(const std::string &input, std::size_t limit) {
    auto end = std::min(input.size(), limit);
    bool truncated = end < input.size();
    if (truncated)
        while (end && (static_cast<unsigned char>(input[end]) & 0xc0) == 0x80)
            --end;
    std::string clean;
    try {
        clean = nlohmann::json::parse(
                    nlohmann::json(input.substr(0, end))
                        .dump(-1, ' ', false, nlohmann::json::error_handler_t::replace))
                    .get<std::string>();
    } catch (...) {
        return {};
    }
    if (clean.size() > limit) {
        end = limit;
        while (end && (static_cast<unsigned char>(clean[end]) & 0xc0) == 0x80)
            --end;
        clean.resize(end);
        truncated = true;
    }
    std::string result;
    for (const unsigned char c : clean) {
        if (c < 32 || c == 127) {
            result.push_back(' ');
        } else {
            if (c == '\\' || c == '`' || c == '*' || c == '_' || c == '[' || c == ']' || c == '<' ||
                c == '>')
                result.push_back('\\');
            result.push_back(static_cast<char>(c));
        }
    }
    if (truncated)
        result += "…";
    return result;
}

bool safeUrl(const std::string &url) {
    const std::size_t prefix = url.rfind("https://", 0) == 0  ? 8
                               : url.rfind("http://", 0) == 0 ? 7
                                                              : 0;
    if (!prefix || url.size() > 2048 || url.find_first_of(" \t\r\n<>\\[]()\"") != std::string::npos)
        return false;
    const auto end = url.find_first_of("/?#", prefix);
    const auto authority = url.substr(prefix, end - prefix);
    if (authority.empty() || authority.find('@') != std::string::npos)
        return false;
    return std::none_of(url.begin(), url.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

} /* namespace */

void TurnFinalization::rememberEvidence(const tool::Result &result) {
    if (result.status != tool::Status::Success || !result.output)
        return;
    const auto append = [&](std::string value) {
        if (value.empty() ||
            std::find(evidence_.begin(), evidence_.end(), value) != evidence_.end())
            return;
        if (evidence_.size() == 4)
            evidence_.erase(evidence_.begin());
        evidence_.push_back(std::move(value));
    };
    if (result.evidence.empty() && result.output->is_string())
        append("Tool output: " + excerpt(result.output->get_ref<const std::string &>(), 400));
    std::size_t sources = 0;
    for (const auto &item : result.evidence) {
        if (item.source_url.empty()) {
            append("Tool output: " + excerpt(item.text, 400));
            continue;
        }
        if (!safeUrl(item.source_url))
            continue;
        std::string text = "Source: " + item.source_url;
        if (!item.title.empty())
            text += " — " + excerpt(item.title, 160);
        if (!item.text.empty())
            text += "\n  Excerpt: " + excerpt(item.text, 300);
        append(std::move(text));
        if (++sources == 2)
            break;
    }
}

void TurnFinalization::remember(const tool::Result &result) {
    rememberEvidence(result);
    rememberFailure(result);
}

void TurnFinalization::rememberFailure(const tool::Result &result) {
    if (!result.error || result.status == tool::Status::Success ||
        result.status == tool::Status::Cancelled || result.status == tool::Status::Denied)
        return;
    const auto &code = result.error->code;
    if (code.empty() || code.size() > 80 ||
        !std::all_of(code.begin(), code.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_';
        }))
        return;
    const auto value = code + ": " + excerpt(result.error->message, 160);
    if (std::find(diagnostics_.begin(), diagnostics_.end(), value) != diagnostics_.end())
        return;
    if (diagnostics_.size() == 2)
        diagnostics_.erase(diagnostics_.begin());
    diagnostics_.push_back(value);
}

std::string TurnFinalization::fallback(bool search_limit) const {
    std::string text =
        search_limit ? "The local web search budget was exhausted; I could not finish a synthesis."
                     : "The local tool round limit was reached; I could not finish a synthesis.";
    if (evidence_.empty()) {
        text += " No usable excerpts were available.";
    } else {
        text += " Available excerpts (not independently verified):";
        for (const auto &item : evidence_)
            text += "\n- " + item;
    }
    if (!diagnostics_.empty()) {
        text += "\nRecent tool errors:";
        for (const auto &item : diagnostics_)
            text += "\n- " + item;
    }
    return text;
}

} /* namespace octopus::chat */
