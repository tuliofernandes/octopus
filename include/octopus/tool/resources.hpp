#pragma once

#include <filesystem>

namespace octopus::tool {

/* Resolve resources for the running executable independently of invocation. */
std::filesystem::path resourceRoot();

/* Inspect the resource layout for an explicit absolute executable path. */
std::filesystem::path resourceRoot(const std::filesystem::path &executable);

/* Keeps the validated daemon catalog anchored for the service lifetime. */
class TrustedToolRoot {
  public:
    explicit TrustedToolRoot(const std::filesystem::path &root);
    ~TrustedToolRoot();

    TrustedToolRoot(const TrustedToolRoot &) = delete;
    TrustedToolRoot &operator=(const TrustedToolRoot &) = delete;

    std::filesystem::path anchoredPath() const;

  private:
    int fd_;
};

} /* namespace octopus::tool */
