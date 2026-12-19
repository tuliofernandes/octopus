#include "octopus/tool/module.hpp"
#include "octopus/tool/resources.hpp"
#include "octopus/tool/tool.hpp"

#include <algorithm>
#include <dlfcn.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace octopus::tool {

namespace {

void requireTrusted(const std::filesystem::path &path, bool directory) {
    struct stat status{};
    if (lstat(path.c_str(), &status) != 0 ||
        (directory ? !S_ISDIR(status.st_mode) : !S_ISREG(status.st_mode)) ||
        (status.st_uid != 0 && status.st_uid != geteuid()) ||
        (status.st_mode & (S_IWGRP | S_IWOTH)))
        throw std::runtime_error("untrusted Octopus tool resource: " + path.string());
}

void loadNativeTools(Registry &registry, const std::filesystem::path &root,
                     std::shared_ptr<const infra::os::ExecutionContext> context) {
    namespace fs = std::filesystem;

    std::vector<fs::path> manifests;
    for (const auto &category : fs::directory_iterator(root)) {
        if (!category.is_directory())
            continue;
        if (context)
            requireTrusted(category.path(), true);
        for (const auto &tool : fs::directory_iterator(category.path())) {
            const auto manifest = tool.path() / "manifest.json";
            if (tool.is_directory() && fs::exists(manifest)) {
                if (context) {
                    requireTrusted(tool.path(), true);
                    requireTrusted(manifest, false);
                }
                manifests.push_back(tool.path());
            }
        }
    }
    std::sort(manifests.begin(), manifests.end());
    for (const auto &dir : manifests) {
        auto definition =
            loadManifest(root, dir.parent_path().filename().string(), dir.filename().string());
        const auto path = dir / (std::string("tool") + OCTOPUS_MODULE_SUFFIX);
        if (context)
            requireTrusted(path, false);
        void *raw = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!raw)
            throw std::runtime_error("cannot load tool " + path.string() + ": " + dlerror());
        /**
         * Registered callbacks retain the library: their function pointers
         * must remain valid until the registry releases its entries.
         */
        auto library = std::shared_ptr<void>(raw, [](void *p) { dlclose(p); });
        dlerror();
        auto entry = reinterpret_cast<ToolModuleEntry>(dlsym(raw, "octopusToolModule"));
        const char *error = dlerror();
        if (error || !entry)
            throw std::runtime_error("invalid tool entry point: " + path.string());
        const ToolModule *module = entry();
        if (!module || module->version != kToolModuleVersion)
            throw std::runtime_error("invalid tool module (expected ABI v7): " + path.string());
        const bool stateful = module->create && module->destroy && module->execute_stateful;
        if ((!stateful &&
             (!module->execute || module->create || module->destroy || module->execute_stateful)) ||
            (stateful && module->execute))
            throw std::runtime_error("invalid tool module callbacks: " + path.string());
        std::shared_ptr<void> state;
        if (stateful) {
            void *raw_state = module->create();
            if (!raw_state)
                throw std::runtime_error("tool module state creation failed: " + path.string());
            const auto destroy = module->destroy;
            state = std::shared_ptr<void>(raw_state,
                                          [library, destroy](void *value) { destroy(value); });
        }
        auto validate = module->validate_semantics;
        auto execute = module->execute;
        auto label = module->label;
        auto proposal_key = module->proposal_key;
        auto execute_stateful = module->execute_stateful;
        if (!registry.addProgressive(
                std::move(definition),
                [library, state, execute, execute_stateful,
                 context](const auto &args, const auto *cancel, auto *sink) {
                    return execute_stateful
                               ? execute_stateful(state.get(), args, cancel, sink, context.get())
                               : execute(args, cancel, sink, context.get());
                },
                validate ? ArgumentValidator(
                               [library, validate](const auto &args) { return validate(args); })
                         : ArgumentValidator{},
                label ? ActivityLabel([library, label](const auto &args) { return label(args); })
                      : ActivityLabel{},
                proposal_key ? ProposalKey([library, proposal_key](const auto &args) {
                    return proposal_key(args);
                })
                             : ProposalKey{}))
            throw std::runtime_error("failed to register tool: " + dir.string());
    }
}

} /* namespace */

void loadTools(Registry &registry, const std::filesystem::path &root) {
    loadNativeTools(registry, root, {});
}

void loadTools(Registry &registry, const TrustedToolRoot &root,
               std::shared_ptr<const infra::os::ExecutionContext> context) {
    if (!context)
        throw std::runtime_error("a trusted tool catalog requires an execution context");
    const auto path = root.anchoredPath();
    requireTrusted(path, true);
    loadNativeTools(registry, path, std::move(context));
}

} /* namespace octopus::tool */
