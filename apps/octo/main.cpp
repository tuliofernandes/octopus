#include "octopus/cli/cli.hpp"
#include "octopus/cli/remote.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

std::vector<std::string> argvToStrings(int argc, char **argv) {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        arguments.emplace_back(argv[index]);
    }
    return arguments;
}

} /* namespace */

int main(int argc, char **argv) {
    auto arguments = argvToStrings(argc, argv);
    const bool check_only = arguments.size() > 1 && arguments[1] == "--check-arguments";
    if (check_only)
        arguments.erase(arguments.begin() + 1);
    const auto cli = octopus::parseCli(arguments);
    if (cli.ok && !cli.help.empty()) {
        std::cout << cli.help;
    }
    if (!cli.error.empty()) {
        std::cerr << cli.error << '\n' << cli.help;
    }
    if (!cli.ok || !cli.help.empty()) {
        return cli.exit_code;
    }

    if (check_only && (cli.options.mode == octopus::CliMode::Interactive ||
                       cli.options.mode == octopus::CliMode::Ask))
        return 10;
    return octopus::runRemote(cli.options);
}
