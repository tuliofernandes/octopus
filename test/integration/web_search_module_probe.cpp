#include "octopus/tool/tool.hpp"

#include <chrono>
#include <exception>
#include <iostream>

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "usage: web_search_module_probe TOOL_ROOT JSON_ARGUMENTS\n";
        return 2;
    }
    try {
        octopus::tool::Registry registry;
        octopus::tool::loadTools(registry, argv[1]);
        octopus::tool::AllowAllSecurityPolicy policy;
        octopus::tool::Executor executor(registry, policy);
        const auto result =
            executor.execute({"web-search-smoke", "web.search", nlohmann::json::parse(argv[2])});
        nlohmann::json record = {{"call_id", result.call_id},
                                 {"payload", octopus::tool::resultPayload(result)}};
        if (result.duration)
            record["duration_ms"] =
                std::chrono::duration_cast<std::chrono::milliseconds>(*result.duration).count();
        std::cout << record.dump() << '\n';
        return result.status == octopus::tool::Status::Success ? 0 : 1;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
