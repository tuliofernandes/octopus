#include "address.hpp"
#include "octopus/tool/module.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <ifaddrs.h>
#include <memory>
#include <net/if.h>
#include <netinet/in.h>
#include <string>
#include <tuple>
#include <vector>

namespace {

std::string validate(const nlohmann::json &) { return {}; }

octopus::tool::Outcome execute(const nlohmann::json &,
                               const octopus::core::CancellationToken *cancel,
                               octopus::tool::ActivitySink *) {
    if (cancel && cancel->isCancellationRequested())
        return {octopus::tool::Status::Cancelled, "cancelled"};
    ifaddrs *raw = nullptr;
    if (getifaddrs(&raw) != 0)
        return {octopus::tool::Status::Failure,
                {{"error", "getifaddrs failed"}, {"detail", std::strerror(errno)}}};
    std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> addresses(raw, freeifaddrs);
    std::vector<nlohmann::json> items;
    bool truncated = false;
    for (auto *entry = addresses.get(); entry; entry = entry->ifa_next) {
        if (cancel && cancel->isCancellationRequested())
            return {octopus::tool::Status::Cancelled, "cancelled"};
        if (!entry->ifa_addr || !entry->ifa_name || !(entry->ifa_flags & IFF_UP) ||
            (entry->ifa_flags & IFF_LOOPBACK))
            continue;
        const auto family = entry->ifa_addr->sa_family;
        const void *binary = nullptr;
        if (family == AF_INET)
            binary = &reinterpret_cast<const sockaddr_in *>(entry->ifa_addr)->sin_addr;
        else if (family == AF_INET6)
            binary = &reinterpret_cast<const sockaddr_in6 *>(entry->ifa_addr)->sin6_addr;
        else
            continue;
        const auto scope =
            octopus::tool::os_network_addresses::classify(family, binary, entry->ifa_flags);
        if (scope == octopus::tool::os_network_addresses::AddressScope::Excluded)
            continue;
        char text[INET6_ADDRSTRLEN]{};
        if (!inet_ntop(family, binary, text, sizeof(text)))
            return {octopus::tool::Status::Failure, {{"error", "inet_ntop failed"}}};
        if (items.size() == 4096) {
            truncated = true;
            break;
        }
        items.push_back({{"interface", entry->ifa_name},
                         {"family", family == AF_INET ? "ipv4" : "ipv6"},
                         {"address", text},
                         {"scope", scope == octopus::tool::os_network_addresses::AddressScope::Link
                                       ? "link"
                                       : "network"}});
    }
    std::sort(items.begin(), items.end(),
              [](const auto &a, const auto &b) { return a.dump() < b.dump(); });
    items.erase(std::unique(items.begin(), items.end()), items.end());
    return {octopus::tool::Status::Success, {{"addresses", items}, {"truncated", truncated}}};
}

octopus::tool::ActivityDescriptor label(const nlohmann::json &) {
    return {"Inspecting", "local network addresses"};
}

} /* namespace */

extern "C" const octopus::tool::ToolModule *octopusToolModule() {
    static const octopus::tool::ToolModule module{octopus::tool::kToolModuleVersion, validate,
                                                  execute, label};
    return &module;
}
