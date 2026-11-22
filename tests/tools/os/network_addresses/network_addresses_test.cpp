#include "octopus/tool/tool.hpp"
#include "tool/os/network_addresses/address.hpp"

#include <arpa/inet.h>
#include <catch2/catch_test_macros.hpp>

using namespace octopus::tool;

TEST_CASE("os.network_addresses reports valid non-loopback addresses or an empty list") {
    Registry registry;
    loadTools(registry, TOOL_RESOURCE_ROOT);
    AllowAllSecurityPolicy policy;
    const auto result = Executor(registry, policy)
                            .execute({"network", "os.network_addresses", nlohmann::json::object()});
    REQUIRE(result.status == Status::Success);
    REQUIRE(result.output.at("addresses").is_array());
    for (const auto &item : result.output.at("addresses")) {
        CHECK_FALSE(item.at("interface").get<std::string>().empty());
        const auto family = item.at("family").get<std::string>();
        const auto address = item.at("address").get<std::string>();
        unsigned char binary[16]{};
        REQUIRE((family == "ipv4" || family == "ipv6"));
        CHECK(inet_pton(family == "ipv4" ? AF_INET : AF_INET6, address.c_str(), binary) == 1);
        CHECK(address != "127.0.0.1");
        CHECK(address != "::1");
        CHECK((item.at("scope") == "link" || item.at("scope") == "network"));
    }
}

TEST_CASE("local network classification rejects loopback and marks link-local addresses") {
    using namespace octopus::tool::os_network_addresses;
    in_addr ipv4{};
    REQUIRE(inet_pton(AF_INET, "127.0.0.8", &ipv4) == 1);
    CHECK(classify(AF_INET, &ipv4, IFF_UP) == AddressScope::Excluded);
    REQUIRE(inet_pton(AF_INET, "192.0.2.1", &ipv4) == 1);
    CHECK(classify(AF_INET, &ipv4, IFF_UP) == AddressScope::Network);
    CHECK(classify(AF_INET, &ipv4, IFF_UP | IFF_LOOPBACK) == AddressScope::Excluded);
    CHECK(classify(AF_INET, &ipv4, 0) == AddressScope::Excluded);
    REQUIRE(inet_pton(AF_INET, "169.254.1.2", &ipv4) == 1);
    CHECK(classify(AF_INET, &ipv4, IFF_UP) == AddressScope::Link);
    in6_addr ipv6{};
    REQUIRE(inet_pton(AF_INET6, "::1", &ipv6) == 1);
    CHECK(classify(AF_INET6, &ipv6, IFF_UP) == AddressScope::Excluded);
    REQUIRE(inet_pton(AF_INET6, "fe80::1", &ipv6) == 1);
    CHECK(classify(AF_INET6, &ipv6, IFF_UP) == AddressScope::Link);
}
