#include "timestamps.hpp"

#include <ctime>
#include <iomanip>
#include <sstream>

namespace octopus::tool::web_search {

std::string utcNow() {
    const auto now = std::time(nullptr);
    std::tm utc{};
    if (now == static_cast<std::time_t>(-1) || !gmtime_r(&now, &utc))
        return {};
    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

} /* namespace octopus::tool::web_search */
