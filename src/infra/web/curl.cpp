#include "octopus/infra/web/http.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <curl/curl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <vector>

namespace octopus::infra::web {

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

struct HeaderCapture {
    std::optional<std::string> retry_after;
    std::size_t bytes = 0;
    bool invalid = false;
};

std::size_t captureHeader(char *data, std::size_t size, std::size_t count, void *opaque) noexcept {
    if (size && count > std::numeric_limits<std::size_t>::max() / size)
        return 0;
    const auto bytes = size * count;
    auto &capture = *static_cast<HeaderCapture *>(opaque);
    if (bytes > 16384 || capture.bytes > 16384 - bytes) {
        capture.invalid = true;
        return bytes;
    }
    capture.bytes += bytes;
    try {
        std::string line(data, bytes);
        if (line.rfind("HTTP/", 0) == 0) {
            capture.retry_after.reset();
            return bytes;
        }
        const auto colon = line.find(':');
        if (colon == std::string::npos)
            return bytes;
        auto name = line.substr(0, colon);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (name != "retry-after")
            return bytes;
        if (capture.retry_after) {
            capture.invalid = true;
            return bytes;
        }
        auto value = line.substr(colon + 1);
        const auto begin = value.find_first_not_of(" \t");
        const auto end = value.find_last_not_of(" \t\r\n");
        if (begin == std::string::npos || end == std::string::npos || end < begin ||
            end - begin + 1 > 128) {
            capture.invalid = true;
            return bytes;
        }
        value = value.substr(begin, end - begin + 1);
        if (std::any_of(value.begin(), value.end(),
                        [](unsigned char c) { return c < 32 || c >= 127; })) {
            capture.invalid = true;
            return bytes;
        }
        capture.retry_after = std::move(value);
        return bytes;
    } catch (...) {
        capture.invalid = true;
        return bytes;
    }
}

struct SessionSlot {
    CURL *easy = nullptr;
    CURLM *multi = nullptr;

    SessionSlot() {
        easy = curl_easy_init();
        multi = curl_multi_init();
        if (easy) {
            /* Ativa cookies em memoria para manter a sessao entre chamadas */
            curl_easy_setopt(easy, CURLOPT_COOKIEFILE, "");
        }
    }

    ~SessionSlot() {
        if (easy)
            curl_easy_cleanup(easy);
        if (multi)
            curl_multi_cleanup(multi);
    }

    SessionSlot(const SessionSlot &) = delete;
    SessionSlot &operator=(const SessionSlot &) = delete;
};

} /* namespace */

class CurlHttpTransport final : public HttpTransport {
  public:
    explicit CurlHttpTransport(HttpOptions options) : options_(std::move(options)) {}

    HttpResponse get(const HttpRequest &request, const core::CancellationToken *cancel) override {
        return perform(request, cancel, false);
    }

    HttpResponse post(const HttpRequest &request, const core::CancellationToken *cancel) override {
        return perform(request, cancel, true);
    }

    void resetSession() override {
        std::lock_guard<std::mutex> lock(mutex_);
        session_.reset();
    }

  private:
    HttpResponse perform(const HttpRequest &, const core::CancellationToken *, bool post);
    HttpOptions options_;
    std::mutex mutex_;
    std::shared_ptr<void> session_;
};

std::unique_ptr<HttpTransport> makeHttpTransport(HttpOptions options) {
    return std::make_unique<CurlHttpTransport>(std::move(options));
}

HttpResponse CurlHttpTransport::perform(const HttpRequest &request,
                                        const core::CancellationToken *cancel, bool post) {
    if (cancel && cancel->isCancellationRequested())
        return {0, {}, {}, true};
    const auto timeout_ms =
        std::min(options_.timeout_ms, request.timeout_ms.value_or(options_.timeout_ms));
    if (timeout_ms <= 0)
        return {0, {}, HttpFailure::Timeout, false};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    if (post &&
        request.body.size() > static_cast<std::size_t>(std::numeric_limits<curl_off_t>::max()))
        return {0, {}, HttpFailure::Network, false};
    static const CurlGlobal global;
    if (global.status != CURLE_OK)
        return {0, {}, HttpFailure::Network, false};
    const auto *version = curl_version_info(CURLVERSION_NOW);
    if (!version || !(version->features & CURL_VERSION_SSL) ||
        !(version->features & CURL_VERSION_ASYNCHDNS))
        return {0, {}, HttpFailure::Network, false};

    using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
    Headers headers(nullptr, curl_slist_free_all);

    std::lock_guard<std::mutex> lock(mutex_);
    if (!session_)
        session_ = std::make_shared<SessionSlot>();
    auto slot = std::static_pointer_cast<SessionSlot>(session_);
    if (!slot || !slot->easy || !slot->multi)
        return {0, {}, HttpFailure::Network, false};

    bool invalidate_session = false;

    struct Cleanup {
        std::shared_ptr<SessionSlot> &slot;
        std::shared_ptr<void> &owner;
        bool &invalidate;
        bool attached = false;

        ~Cleanup() {
            if (attached)
                curl_multi_remove_handle(slot->multi, slot->easy);
            curl_easy_setopt(slot->easy, CURLOPT_HTTPHEADER, nullptr);
            curl_easy_setopt(slot->easy, CURLOPT_POSTFIELDS, nullptr);
            curl_easy_setopt(slot->easy, CURLOPT_WRITEDATA, nullptr);
            curl_easy_setopt(slot->easy, CURLOPT_HEADERDATA, nullptr);
            if (invalidate)
                owner.reset();
        }
    };

    /* curl_easy_reset limpa opcoes da requisicao anterior, mas preserva: */
    /* 1. Cache de conexoes HTTP/2 (keep-alive) e tickets de sessao TLS */
    /* 2. Cookies armazenados em memoria */
    curl_easy_reset(slot->easy);
    curl_easy_setopt(slot->easy, CURLOPT_COOKIEFILE, "");

    std::string url = request.url;
    Buffer buffer{{}, options_.max_body_bytes, false};
    HeaderCapture response_headers;
    Cleanup cleanup{slot, session_, invalidate_session};

    for (const auto &[name, value] : request.headers) {
        const auto header = name + ": " + value;
        auto *list = curl_slist_append(headers.get(), header.c_str());
        if (!list)
            return {0, {}, HttpFailure::Network, false};
        headers.release();
        headers.reset(list);
    }

    bool first = true;
    for (const auto &[name, value] : request.query) {
        if (name.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            value.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            return {0, {}, HttpFailure::Network, false};
        std::unique_ptr<char, decltype(&curl_free)> encoded_name(
            curl_easy_escape(slot->easy, name.data(), static_cast<int>(name.size())), curl_free);
        std::unique_ptr<char, decltype(&curl_free)> encoded_value(
            curl_easy_escape(slot->easy, value.data(), static_cast<int>(value.size())), curl_free);
        if (!encoded_name || !encoded_value)
            return {0, {}, HttpFailure::Network, false};
        url += first ? "?" : "&";
        first = false;
        url += encoded_name.get();
        url += '=';
        url += encoded_value.get();
    }

    const auto set = [&](CURLoption option, auto value) {
        return curl_easy_setopt(slot->easy, option, value) == CURLE_OK;
    };

    /* CURLOPT_ACCEPT_ENCODING com "" habilita todos os encodings compilados no curl (gzip, deflate, br, zstd) */
    if (!set(CURLOPT_URL, url.c_str()) || !set(CURLOPT_PROTOCOLS_STR, "https") ||
        !set(CURLOPT_REDIR_PROTOCOLS_STR, "https") || !set(CURLOPT_FOLLOWLOCATION, 0L) ||
        !set(CURLOPT_SSL_VERIFYPEER, 1L) || !set(CURLOPT_SSL_VERIFYHOST, 2L) ||
        !set(CURLOPT_NOSIGNAL, 1L) ||
        !set(CURLOPT_CONNECTTIMEOUT_MS, options_.connect_timeout_ms) ||
        !set(CURLOPT_TIMEOUT_MS, timeout_ms) || !set(CURLOPT_HTTPHEADER, headers.get()) ||
        !set(CURLOPT_ACCEPT_ENCODING, "") || !set(CURLOPT_WRITEFUNCTION, writeBody) ||
        !set(CURLOPT_WRITEDATA, &buffer) || !set(CURLOPT_HEADERFUNCTION, captureHeader) ||
        !set(CURLOPT_HEADERDATA, &response_headers) ||
        (!options_.ca_file.empty() && !set(CURLOPT_CAINFO, options_.ca_file.c_str())))
        return {0, {}, HttpFailure::Network, false};

    if (post) {
        if (!set(CURLOPT_POST, 1L) ||
            !set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(request.body.size())) ||
            !set(CURLOPT_POSTFIELDS, request.body.data()))
            return {0, {}, HttpFailure::Network, false};
    } else if (!set(CURLOPT_HTTPGET, 1L)) {
        return {0, {}, HttpFailure::Network, false};
    }

    if (curl_multi_add_handle(slot->multi, slot->easy) != CURLM_OK)
        return {0, {}, HttpFailure::Network, false};

    cleanup.attached = true;

    int running = 0;
    do {
        if (cancel && cancel->isCancellationRequested()) {
            invalidate_session = true;
            return {0, {}, {}, true};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            invalidate_session = true;
            return {0, {}, HttpFailure::Timeout, false};
        }
        if (curl_multi_perform(slot->multi, &running) != CURLM_OK) {
            invalidate_session = true;
            return {0, {}, HttpFailure::Network, false};
        }
        if (running && curl_multi_poll(slot->multi, nullptr, 0, 100, nullptr) != CURLM_OK) {
            invalidate_session = true;
            return {0, {}, HttpFailure::Network, false};
        }
    } while (running);

    if (cancel && cancel->isCancellationRequested()) {
        invalidate_session = true;
        return {0, {}, {}, true};
    }

    int messages = 0;
    auto *message = curl_multi_info_read(slot->multi, &messages);
    if (!message || message->msg != CURLMSG_DONE) {
        invalidate_session = true;
        return {0, {}, HttpFailure::Network, false};
    }
    if (buffer.exceeded) {
        invalidate_session = true;
        return {0, {}, HttpFailure::ResponseTooLarge, false};
    }
    if (message->data.result != CURLE_OK) {
        invalidate_session = true;
        return {0,
                {},
                message->data.result == CURLE_OPERATION_TIMEDOUT ? HttpFailure::Timeout
                                                                 : HttpFailure::Network,
                false};
    }

    long status = 0;
    if (curl_easy_getinfo(slot->easy, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK) {
        invalidate_session = true;
        return {0, {}, HttpFailure::Network, false};
    }

    return {status,
            std::move(buffer.text),
            {},
            false,
            response_headers.invalid ? std::nullopt : std::move(response_headers.retry_after)};
}

} /* namespace octopus::infra::web */
