#pragma once

#include "octopus/tool/tool.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace octopus::test {

struct Scenario {
    std::string name;
    nlohmann::json arguments;
    tool::Status expected_status;
    std::function<void(const tool::Result &)> verify = {};
};

/* Loads native modules and checks their public executor results with Catch2 assertions. */
void checkConformance(const std::filesystem::path &root, const std::string &identity,
                      const std::vector<Scenario> &scenarios);

} /* namespace octopus::test */
