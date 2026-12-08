#include "octopus/infra/web/url.hpp"

#include <curl/curl.h>
#include <memory>

namespace octopus::infra::web {
std::optional<std::string> urlHost(const std::string &value) {
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, value.c_str(), 0) != CURLUE_OK)
        return std::nullopt;
    char *raw = nullptr;
    if (curl_url_get(url.get(), CURLUPART_HOST, &raw, 0) != CURLUE_OK)
        return std::nullopt;
    std::unique_ptr<char, decltype(&curl_free)> host(raw, curl_free);
    return std::string(host.get());
}
} /* namespace octopus::infra::web */
