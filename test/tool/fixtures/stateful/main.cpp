#include "octopus/tool/module.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

void record(const std::string &event) {
    if (const auto *path = std::getenv("OCTOPUS_STATEFUL_FIXTURE_LOG"))
        std::ofstream(path, std::ios::app) << event << '\n';
}

struct ModuleLifetime {
    ~ModuleLifetime() { record("unload"); }
} lifetime;

struct State {
    unsigned calls = 0;
};

void *create() {
    record("create");
    if (const auto *mode = std::getenv("OCTOPUS_STATEFUL_FIXTURE_MODE");
        mode && std::string(mode) == "null")
        return nullptr;
    return new State;
}

void destroy(void *context) {
    record("destroy");
    if (const auto *gate = std::getenv("OCTOPUS_STATEFUL_FIXTURE_DESTROY_GATE")) {
        using namespace std::chrono_literals;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        std::error_code error;
        while (std::chrono::steady_clock::now() < deadline && !std::filesystem::exists(gate, error))
            std::this_thread::sleep_for(5ms);
        record("destroyed");
    }
    delete static_cast<State *>(context);
}

octopus::tool::Outcome execute(void *context, const nlohmann::json &,
                               const octopus::core::CancellationToken *,
                               octopus::tool::ActivitySink *,
                               const octopus::infra::os::ExecutionContext *) {
    return octopus::tool::Outcome::success(++static_cast<State *>(context)->calls);
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion,
                                                  nullptr,
                                                  nullptr,
                                                  nullptr,
                                                  create,
                                                  destroy,
#ifdef OCTOPUS_STATEFUL_FIXTURE_INCOMPLETE
                                                  nullptr
#else
                                                  execute
#endif
    };
    return &module;
}
