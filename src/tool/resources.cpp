#include "octopus/tool/resources.hpp"

#include <stdexcept>

namespace octopus::tool {

namespace fs = std::filesystem;

namespace {

fs::path runningExecutable() {
#if defined(__linux__)
    const fs::path image("/proc/self/exe");
    const auto path = fs::read_symlink(image);
    if (!path.is_absolute())
        throw std::runtime_error("cannot identify the running executable");
    const auto canonical = fs::canonical(path);
    if (!fs::equivalent(canonical, image))
        throw std::runtime_error("cannot identify the running executable");
    return canonical;
#else
    throw std::runtime_error("running executable resolution is unavailable on this platform");
#endif
}

fs::path resourceRootAt(const fs::path &executable) {
    const auto directory = executable.parent_path();
    const auto adjacent = directory / "share/octopus/tools";
    const bool has_adjacent = fs::is_directory(adjacent);
    if (directory.filename() == "bin") {
        const auto installed = directory.parent_path() / "share/octopus/tools";
        if (fs::is_directory(installed)) {
            if (has_adjacent)
                throw std::runtime_error("ambiguous tool resource directories for " +
                                         executable.string());
            return installed;
        }
    }
    if (has_adjacent)
        return adjacent;
    throw std::runtime_error("tool resource directory not found for " + executable.string());
}

} /* namespace */

fs::path resourceRoot(const fs::path &executable) {
    if (!executable.is_absolute())
        throw std::runtime_error("tool resource lookup requires an absolute executable path");
    return resourceRootAt(fs::canonical(executable));
}

fs::path resourceRoot() { return resourceRootAt(runningExecutable()); }

} /* namespace octopus::tool */
