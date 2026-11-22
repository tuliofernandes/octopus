#include "octopus/tool/module.hpp"

#include <array>
#include <fstream>
#include <string>
#include <sys/utsname.h>

namespace {

std::string unquote(std::string value) {
    if (value.size() < 2 || (value.front() != '"' && value.front() != '\''))
        return value;
    const char quote = value.front();
    if (value.back() != quote)
        return {};
    std::string result;
    for (std::size_t i = 1; i + 1 < value.size(); ++i) {
        if (quote == '"' && value[i] == '\\' && i + 2 < value.size()) {
            const char next = value[i + 1];
            if (next == '$' || next == '`' || next == '"' || next == '\\')
                ++i;
        }
        result.push_back(value[i]);
    }
    return result;
}

nlohmann::json distribution() {
    for (const char *path : {"/etc/os-release", "/usr/lib/os-release"}) {
        std::ifstream input(path, std::ios::binary);
        if (!input)
            continue;
        std::array<char, 65537> buffer{};
        input.read(buffer.data(), buffer.size());
        const auto size = static_cast<std::size_t>(input.gcount());
        if (size == buffer.size() || input.bad())
            return nullptr;
        const std::string content(buffer.data(), size);
        nlohmann::json result = {
            {"pretty_name", nullptr}, {"id", nullptr}, {"version_id", nullptr}};
        for (std::size_t start = 0; start < content.size();) {
            const auto end = content.find('\n', start);
            auto line = content.substr(start, end == std::string::npos ? end : end - start);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            const auto equals = line.find('=');
            if (equals != std::string::npos) {
                const auto key = line.substr(0, equals);
                const char *field = key == "PRETTY_NAME"  ? "pretty_name"
                                    : key == "ID"         ? "id"
                                    : key == "VERSION_ID" ? "version_id"
                                                          : nullptr;
                if (field) {
                    auto value = unquote(line.substr(equals + 1));
                    if (!value.empty())
                        result[field] = std::move(value);
                }
            }
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        result["source"] = path;
        return result;
    }
    return nullptr;
}

std::string validate(const nlohmann::json &) { return {}; }

octopus::tool::Outcome execute(const nlohmann::json &,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *) {
    if (cancel && cancel->isCancellationRequested())
        return {octopus::tool::Status::Cancelled, "cancelled"};
    struct utsname info{};
    if (uname(&info) != 0)
        return {octopus::tool::Status::Failure, {{"error", "uname failed"}}};
    return {octopus::tool::Status::Success,
            {{"distribution", distribution()},
             {"kernel",
              {{"name", info.sysname},
               {"release", info.release},
               {"version", info.version},
               {"architecture", info.machine}}}}};
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &) {
    return {"Inspecting", "operating system and kernel"};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, validate,
                                                  execute, label};
    return &module;
}
