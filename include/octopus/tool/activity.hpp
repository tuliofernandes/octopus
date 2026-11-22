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

struct ActivityDetail {
    std::string stream, text;
};

class ActivitySink {
  public:
    virtual ~ActivitySink() = default;
    virtual void update(const ActivityDetail &) = 0;
};

/* Borrowed synchronous observer; exceptions never change operational results. */
class ActivityObserver {
  public:
    virtual ~ActivityObserver() = default;
    virtual void started(const ActivityStart &) = 0;

    virtual void updated(const ActivityStart &, const ActivityDetail &) {}

    virtual void finished(const ActivityStart &, const Result &) = 0;
};

} /* namespace octopus::tool */
