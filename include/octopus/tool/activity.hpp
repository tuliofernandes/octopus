#pragma once

#include <string>

namespace octopus::tool {

struct Result;

struct ActivityDescriptor {
    std::string action, target;
};

struct ActivityStart {
    std::string call_id, identity;
    ActivityDescriptor descriptor;
};

/* Borrowed synchronous observer; exceptions never change operational results. */
class ActivityObserver {
  public:
    virtual ~ActivityObserver() = default;
    virtual void started(const ActivityStart &) = 0;
    virtual void finished(const ActivityStart &, const Result &) = 0;
};

} /* namespace octopus::tool */
