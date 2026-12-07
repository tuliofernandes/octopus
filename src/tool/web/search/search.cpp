#include "search.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <regex>
#include <set>
#include <sstream>

namespace octopus::tool::web_search {

namespace {

bool utf8(const std::string &s, std::size_t &count, bool query = false) {
    count = 0;
    bool visible = false;
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i++]);
        unsigned cp = c;
        int rest = 0;
        if (c >= 0xc2 && c <= 0xdf) {
            cp = c & 31;
            rest = 1;
        } else if (c >= 0xe0 && c <= 0xef) {
            cp = c & 15;
            rest = 2;
        } else if (c >= 0xf0 && c <= 0xf4) {
            cp = c & 7;
            rest = 3;
        } else if (c >= 0x80)
            return false;
        const auto width = rest;
        while (rest--) {
            if (i == s.size())
                return false;
            const auto next = static_cast<unsigned char>(s[i++]);
            if ((next & 0xc0) != 0x80)
                return false;
            cp = (cp << 6) | (next & 63);
        }
        if ((width == 1 && cp < 0x80) || (width == 2 && cp < 0x800) ||
            (width == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return false;
        if (query && (cp < 32 || (cp >= 127 && cp <= 159)))
            return false;
        visible |= !(cp == 32 || cp == 0xa0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) ||
                     cp == 0x2028 || cp == 0x2029 || cp == 0x202f || cp == 0x205f || cp == 0x3000);
        ++count;
    }
    return !query || visible;
}

bool member(const std::string &list, const std::string &value) {
    return list.find(" " + value + " ") != std::string::npos;
}

void shorten(std::string &s) {
    auto n = s.size() / 2;
    while (n && (static_cast<unsigned char>(s[n]) & 0xc0) == 0x80)
        --n;
    s.resize(n);
}

} /* namespace */

SearchRequest normalize(const nlohmann::json &args) {
    SearchRequest request;
    request.query = args.at("query").get<std::string>();
    request.max_results = args.value("max_results", 5);
    request.category = args.value("category", std::string("general"));
    if (args.contains("language"))
        request.language = args.at("language").get<std::string>();
    if (args.contains("country")) {
        auto country = args.at("country").get<std::string>();
        for (auto &c : country)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        request.country = std::move(country);
    }
    if (args.contains("time_range"))
        request.time_range = args.at("time_range").get<std::string>();
    return request;
}

std::string validate(const nlohmann::json &args) {
    try {
        if (!args.is_object() || !args.contains("query") || !args.at("query").is_string())
            return "query must be a string";
        for (const auto &item : args.items())
            if (!member(" query max_results language country time_range category ", item.key()))
                return "Unknown argument";
        const auto query = args.at("query").get<std::string>();
        std::size_t count = 0;
        if (query.size() > 2400 || !utf8(query, count, true) || count > 600)
            return "query must contain 1-600 valid UTF-8 characters without controls (at most 2400 "
                   "bytes)";
        if (args.contains("max_results") &&
            (!args.at("max_results").is_number_integer() || args.at("max_results") < 1 ||
             args.at("max_results") > 10))
            return "max_results must be 1-10";
        const auto request = normalize(args);
        if (request.category != "general" && request.category != "news")
            return "Invalid category";
        if (request.language &&
            !member(
                " aa ab ae af ak am an ar as av ay az ba be bg bh bi bm bn bo br bs ca ce ch co cr "
                "cs cu cv cy da de dv dz ee el en eo es et eu fa ff fi fj fo fr fy ga gd gl gn gu "
                "gv ha he hi ho hr ht hu hy hz ia id ie ig ii ik io is it iu ja jv ka kg ki kj kk "
                "kl km kn ko kr ks ku kv kw ky la lb lg li ln lo lt lu lv mg mh mi mk ml mn mr ms "
                "mt my na nb nd ne ng nl nn no nr nv ny oc oj om or os pa pi pl ps pt qu rm rn ro "
                "ru rw sa sc sd se sg si sk sl sm sn so sq sr ss st su sv sw ta te tg th ti tk tl "
                "tn to tr ts tt tw ty ug uk ur uz ve vi vo wa wo xh yi yo za zh zu ",
                *request.language))
            return "Unsupported ISO 639-1 language";
        if (request.country &&
            !member(" AD AE AF AG AI AL AM AO AQ AR AS AT AU AW AX AZ BA BB BD BE BF BG BH BI BJ "
                    "BL BM BN BO BQ BR BS BT BV BW BY BZ CA CC CD CF CG CH CI CK CL CM CN CO CR CU "
                    "CV CW CX CY CZ DE DJ DK DM DO DZ EC EE EG EH ER ES ET FI FJ FK FM FO FR GA GB "
                    "GD GE GF GG GH GI GL GM GN GP GQ GR GS GT GU GW GY HK HM HN HR HT HU ID IE IL "
                    "IM IN IO IQ IR IS IT JE JM JO JP KE KG KH KI KM KN KP KR KW KY KZ LA LB LC LI "
                    "LK LR LS LT LU LV LY MA MC MD ME MF MG MH MK ML MM MN MO MP MQ MR MS MT MU MV "
                    "MW MX MY MZ NA NC NE NF NG NI NL NO NP NR NU NZ OM PA PE PF PG PH PK PL PM PN "
                    "PR PS PT PW PY QA RE RO RS RU RW SA SB SC SD SE SG SH SI SJ SK SL SM SN SO SR "
                    "SS ST SV SX SY SZ TC TD TF TG TH TJ TK TL TM TN TO TR TT TV TW TZ UA UG UM US "
                    "UY UZ VA VC VE VG VI VN VU WF WS YE YT ZA ZM ZW ",
                    *request.country))
            return "Unsupported ISO 3166-1 country";
        if (request.time_range && !member(" hour day week month year ", *request.time_range))
            return "Invalid time_range";
    } catch (...) {
        return "Invalid argument type";
    }
    return {};
}

bool validDate(const std::string &value) {
    if (value.size() < 10 || value.size() > 64)
        return false;
    static const std::regex syntax(
        R"((\d{4})-(\d{2})-(\d{2})(?:T(\d{2}):(\d{2}):(\d{2})(?:\.\d+)?(Z|[+-]\d{2}:\d{2}))?)");
    std::smatch parts;
    if (!std::regex_match(value, parts, syntax))
        return false;
    const auto year = std::stoi(parts[1]), month = std::stoi(parts[2]), day = std::stoi(parts[3]);
    const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year == 0 || month < 1 || month > 12)
        return false;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day < 1 || day > days[month - 1] + (month == 2 && leap))
        return false;
    if (parts[4].matched) {
        if (std::stoi(parts[4]) > 23 || std::stoi(parts[5]) > 59 || std::stoi(parts[6]) > 59)
            return false;
        const auto zone = parts[7].str();
        if (zone != "Z" && (std::stoi(zone.substr(1, 2)) > 23 || std::stoi(zone.substr(4, 2)) > 59))
            return false;
    }
    return true;
}

bool validUrl(const std::string &value) {
    std::size_t count = 0;
    if (!utf8(value, count, true) || value.find_first_of("\\\r\n\t ") != std::string::npos)
        return false;
    for (unsigned char c : value)
        if (c < 32 || c == 127)
            return false;
    const auto prefix = value.rfind("https://", 0) == 0  ? 8U
                        : value.rfind("http://", 0) == 0 ? 7U
                                                         : 0U;
    if (!prefix)
        return false;
    const auto authority = value.substr(prefix, value.find_first_of("/?#", prefix) - prefix);
    return !authority.empty() && authority.find('@') == std::string::npos;
}

std::string utcNow() {
    const auto now = std::time(nullptr);
    std::tm utc{};
    if (now == static_cast<std::time_t>(-1) || !gmtime_r(&now, &utc))
        return {};
    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
}

Outcome run(const nlohmann::json &args, SearchEngine &engine,
            const core::CancellationToken *cancel) {
    if (!validate(args).empty())
        return Outcome::failure(DomainError::make("invalid_request", "Invalid search arguments"));
    if (cancel && cancel->isCancellationRequested())
        return Outcome::cancelled();
    const auto request = normalize(args);
    auto response = engine.search(request, cancel);
    if (response.cancelled || (cancel && cancel->isCancellationRequested()))
        return Outcome::cancelled();
    if (response.error != SearchFailure::None)
        return Outcome::failure(DomainError::make(
            errorCode(response.error),
            response.error == SearchFailure::UnsupportedFilter
                ? "Unsupported search filters; change or omit them only if compatible with the "
                  "request"
                : std::string("Web search unavailable (") + errorCode(response.error) + ")",
            response.detail));
    if (!validDate(response.retrieved_at) || response.retrieved_at.size() <= 10)
        return Outcome::failure(
            DomainError::make("invalid_response", "Search retrieval time unavailable"));
    if (response.provider.empty())
        return Outcome::failure(
            DomainError::make("invalid_response", "Search identity unavailable"));
    const auto basis = response.recency_basis == RecencyBasis::Upstream      ? "upstream"
                       : response.recency_basis == RecencyBasis::Publication ? "publication"
                                                                             : "none";
    nlohmann::json output = {
        {"provider", response.provider},         {"query", request.query},
        {"retrieved_at", response.retrieved_at}, {"recency_basis", basis},
        {"partial", response.partial},           {"results", nlohmann::json::array()},
        {"truncated", response.truncated}};
    if (response.search_origin) {
        output["search_origin"] = *response.search_origin;
        output["http_status"] = response.http_status;
        output["http_attempts"] = 1;
    }
    std::set<std::string> urls;
    for (auto &source : response.results) {
        if (!validUrl(source.url) || (source.published_at && !validDate(*source.published_at)) ||
            (source.updated_at && !validDate(*source.updated_at)))
            return Outcome::failure(
                DomainError::make("invalid_response", "Invalid source metadata"));
        if (!urls.insert(source.url).second)
            continue;
        if (output["results"].size() >= static_cast<std::size_t>(request.max_results)) {
            output["truncated"] = true;
            break;
        }
        nlohmann::json row = {{"title", source.title},
                              {"url", source.url},
                              {"snippets", source.snippets},
                              {"published_at", source.published_at
                                                   ? nlohmann::json(*source.published_at)
                                                   : nlohmann::json(nullptr)},
                              {"updated_at", source.updated_at ? nlohmann::json(*source.updated_at)
                                                               : nlohmann::json(nullptr)}};
        output["results"].push_back(std::move(row));
    }
    while (output.dump().size() > 16384 && !output["results"].empty()) {
        output["truncated"] = true;
        auto &last = output["results"].back();
        if (!last["snippets"].empty() &&
            last["snippets"].back().get_ref<const std::string &>().size() > 64) {
            auto text = last["snippets"].back().get<std::string>();
            shorten(text);
            last["snippets"].back() = std::move(text);
        } else
            output["results"].erase(output["results"].size() - 1);
    }
    return Outcome::success(std::move(output));
}

} /* namespace octopus::tool::web_search */
