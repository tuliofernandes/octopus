#pragma once

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>

namespace octopus::tool::os_network_addresses {

enum class AddressScope { Excluded, Link, Network };

inline AddressScope classify(int family, const void *address, unsigned flags) {
    if (!address || !(flags & IFF_UP) || (flags & IFF_LOOPBACK))
        return AddressScope::Excluded;
    if (family == AF_INET) {
        const auto host = ntohl(static_cast<const in_addr *>(address)->s_addr);
        if ((host >> 24) == 127 || host == INADDR_ANY)
            return AddressScope::Excluded;
        return (host >> 16) == 0xa9fe ? AddressScope::Link : AddressScope::Network;
    }
    if (family == AF_INET6) {
        const auto *addr = static_cast<const in6_addr *>(address);
        if (IN6_IS_ADDR_LOOPBACK(addr) || IN6_IS_ADDR_UNSPECIFIED(addr))
            return AddressScope::Excluded;
        return IN6_IS_ADDR_LINKLOCAL(addr) ? AddressScope::Link : AddressScope::Network;
    }
    return AddressScope::Excluded;
}

} /* namespace octopus::tool::os_network_addresses */
