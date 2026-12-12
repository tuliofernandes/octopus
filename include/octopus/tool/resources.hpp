#pragma once

#include <filesystem>

namespace octopus::tool {

/* Resolve resources for the running executable independently of invocation. */
std::filesystem::path resourceRoot();

/* Inspect the resource layout for an explicit absolute executable path. */
std::filesystem::path resourceRoot(const std::filesystem::path &executable);

} /* namespace octopus::tool */
