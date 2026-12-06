#include "curl.hpp"

#include <chrono>
#include <curl/curl.h>
#include <limits>
#include <memory>

namespace octopus::tool::web_search {

namespace {

struct CurlGlobal {
    CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);

    ~CurlGlobal() {
        if (status == CURLE_OK)
            curl_global_cleanup();
    }
};

struct Buffer {
    std::string text;
    std::size_t limit;
    bool exceeded = false;
};

std::size_t writeBody(char *data, std::size_t size, std::size_t count, void *opaque) noexcept {
    auto &buffer = *static_cast<Buffer *>(opaque);
    if (size && count > std::numeric_limits<std::size_t>::max() / size) {
        buffer.exceeded = true;
        return 0;
    }
    const auto bytes = size * count;
    if (bytes > buffer.limit - buffer.text.size()) {
        buffer.exceeded = true;
        return 0;
    }
    try {
        buffer.text.append(data, bytes);
        return bytes;
    } catch (...) {
        return 0;
    }
}

} /* namespace */

HttpResponse CurlHttpTransport::get(const HttpRequest &request,
                                    const core::CancellationToken *cancel) {
    if (cancel && cancel->isCancellationRequested())
        return {0, {}, {}, true};
    static const CurlGlobal global;
    if (global.status != CURLE_OK)
        return {0, {}, "network_error", false};
    const auto *version = curl_version_info(CURLVERSION_NOW);
    if (!version || !(version->features & CURL_VERSION_SSL) ||
        !(version->features & CURL_VERSION_ASYNCHDNS))
        return {0, {}, "network_error", false};
    using Easy = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    using Multi = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>;
    using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
    /**
     * Callback and header storage must survive easy cleanup on every return path.
     */
    Headers headers(nullptr, curl_slist_free_all);
    std::string url = request.url;
    Buffer buffer{{}, options_.max_body_bytes, false};
    Easy easy(curl_easy_init(), curl_easy_cleanup);
    Multi multi(curl_multi_init(), curl_multi_cleanup);
    if (!easy || !multi)
        return {0, {}, "network_error", false};
    for (const auto &[name, value] : request.headers) {
        const auto header = name + ": " + value;
        auto *list = curl_slist_append(headers.get(), header.c_str());
        if (!list)
            return {0, {}, "network_error", false};
        headers.release();
        headers.reset(list);
    }
    bool first = true;
    for (const auto &[name, value] : request.query) {
        if (name.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            return {0, {}, "network_error", false};
        std::unique_ptr<char, decltype(&curl_free)> encoded_name(
            curl_easy_escape(easy.get(), name.data(), static_cast<int>(name.size())), curl_free);
        std::unique_ptr<char, decltype(&curl_free)> encoded_value(
            curl_easy_escape(easy.get(), value.data(), static_cast<int>(value.size())), curl_free);
        if (!encoded_name || !encoded_value)
            return {0, {}, "network_error", false};
        url += first ? "?" : "&";
        first = false;
        url += encoded_name.get();
        url += '=';
        url += encoded_value.get();
    }
    const auto set = [&](CURLoption option, auto value) {
        return curl_easy_setopt(easy.get(), option, value) == CURLE_OK;
    };
    if (!set(CURLOPT_URL, url.c_str()) || !set(CURLOPT_PROTOCOLS_STR, "https") ||
        !set(CURLOPT_REDIR_PROTOCOLS_STR, "https") || !set(CURLOPT_FOLLOWLOCATION, 0L) ||
        !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L) ||
        !set(CURLOPT_NOSIGNAL, 1L) ||
        !set(CURLOPT_CONNECTTIMEOUT_MS, options_.connect_timeout_ms) ||
        !set(CURLOPT_TIMEOUT_MS, options_.timeout_ms) || !set(CURLOPT_HTTPGET, 1L) ||
        !set(CURLOPT_HTTPHEADER, headers.get()) || !set(CURLOPT_ACCEPT_ENCODING, "gzip, deflate") ||
        !set(CURLOPT_WRITEFUNCTION, writeBody) || !set(CURLOPT_WRITEDATA, &buffer) ||
        (!options_.ca_file.empty() && !set(CURLOPT_CAINFO, options_.ca_file.c_str())))
        return {0, {}, "network_error", false};
    if (curl_multi_add_handle(multi.get(), easy.get()) != CURLM_OK)
        return {0, {}, "network_error", false};

    /**
     * Detach before any dependent handle, callback buffer or headers are destroyed.
     * All callbacks borrow request-local state only for this synchronous call.
     */
    struct Attached {
        CURLM *multi;
        CURL *easy;

        ~Attached() { curl_multi_remove_handle(multi, easy); }
    } attached{multi.get(), easy.get()};

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.timeout_ms);
    int running = 0;
    do {
        if (cancel && cancel->isCancellationRequested())
            return {0, {}, {}, true};
        if (std::chrono::steady_clock::now() >= deadline)
            return {0, {}, "timeout", false};
        if (curl_multi_perform(multi.get(), &running) != CURLM_OK)
            return {0, {}, "network_error", false};
        if (running && curl_multi_poll(multi.get(), nullptr, 0, 100, nullptr) != CURLM_OK)
            return {0, {}, "network_error", false};
    } while (running);
    if (cancel && cancel->isCancellationRequested())
        return {0, {}, {}, true};
    int messages = 0;
    auto *message = curl_multi_info_read(multi.get(), &messages);
    if (!message || message->msg != CURLMSG_DONE)
        return {0, {}, "network_error", false};
    if (buffer.exceeded)
        return {0, {}, "response_too_large", false};
    if (message->data.result != CURLE_OK)
        return {0,
                {},
                message->data.result == CURLE_OPERATION_TIMEDOUT ? "timeout" : "network_error",
                false};
    long status = 0;
    if (curl_easy_getinfo(easy.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK)
        return {0, {}, "network_error", false};
    return {status, std::move(buffer.text), {}, false};
}

} /* namespace octopus::tool::web_search */
