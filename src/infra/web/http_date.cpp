#include "octopus/infra/web/http_date.hpp"

#include <algorithm>
#include <charconv>
#include <curl/curl.h>
#include <limits>

namespace octopus::infra::web {
std::uint64_t retrySeconds(const std::optional<std::string> &header,
                           std::chrono::system_clock::time_point wall) {
    if (!header || header->empty() || header->size() > 128)
        return 0;
    if (std::all_of(header->begin(), header->end(),
                    [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        std::uint64_t value = 0;
        const auto parsed = std::from_chars(header->data(), header->data() + header->size(), value);
        if (parsed.ec == std::errc::result_out_of_range)
            return std::numeric_limits<std::uint64_t>::max();
        return parsed.ec == std::errc{} ? value : 0;
    }
    for (unsigned char c : *header)
        if (c < 32 || c >= 127)
            return 0;
    const auto date = curl_getdate(header->c_str(), nullptr);
    const auto now =
        std::chrono::duration_cast<std::chrono::seconds>(wall.time_since_epoch()).count();
    if (date == static_cast<std::time_t>(-1) || now < 0 || now > 253402300799LL)
        return 0;
    const long double difference = static_cast<long double>(date) - static_cast<long double>(now);
    if (difference <= 0)
        return 0;
    if (difference >= static_cast<long double>(std::numeric_limits<std::uint64_t>::max()))
        return std::numeric_limits<std::uint64_t>::max();
    return static_cast<std::uint64_t>(difference);
}

} /* namespace octopus::infra::web */
