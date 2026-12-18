#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/daemon/inference_worker.hpp"
#include "octopus/daemon/service.hpp"
#include "octopus/tool/resources.hpp"

#include <filesystem>
#include <iostream>
#include <string_view>
#include <unistd.h>

int main(int argc, char **argv) {
    using namespace octopus;
    using models::alibaba::qwen3_5::Qwen35Integration;
    if (argc == 2 && std::string_view(argv[1]) == "--internal-inference-worker")
        return daemon::runInferenceWorker();
    if (argc == 2 && (std::string_view(argv[1]) == "-h" || std::string_view(argv[1]) == "--help")) {
        std::cout << "Usage: octopusd [--model-path /absolute/path/to/model.gguf]\n";
        return 0;
    }
    if (argc != 1 &&
        (argc != 3 || std::string_view(argv[1]) != "--model-path" || argv[2][0] != '/')) {
        std::cerr << "Usage: octopusd [--model-path /absolute/path/to/model.gguf]\n";
        return 1;
    }
    if (geteuid() == 0 || getuid() != geteuid() || getgid() != getegid()) {
        std::cerr << "Run octopusd as your unprivileged user.\n";
        return 1;
    }
    try {
        const auto model =
            argc == 3 ? std::filesystem::path(argv[2])
                      : std::filesystem::absolute(Qwen35Integration::profile().default_model_path);
        daemon::InferenceWorker worker("/proc/self/exe", model.string());
        Qwen35Integration integration(worker);
        llm::Runtime runtime(integration.modelIntegration(), worker);
        std::filesystem::path tools;
        try {
            tools = tool::resourceRoot();
        } catch (const std::exception &) {
            /* A missing catalog must not disable ask and status. */
        }
        return daemon::serve(runtime,
                             {[&](const auto *token) {
                                  auto result = worker.start(token);
                                  return daemon::Readiness{result.ready, std::move(result.device),
                                                           std::move(result.reason)};
                              },
                              [&] { return worker.alive(); },
                              [&](const auto *token) { worker.setTurnCancellation(token); },
                              [&] { worker.stop(); }},
                             tools);
    } catch (const std::exception &) {
        std::cerr << "octopusd startup_failed\n";
        return 1;
    }
}
