#pragma once

#include "engine.hpp"
#include "http.hpp"

#include <memory>

namespace octopus::tool::web_search {

/**
 * Declaration order releases the engine before its borrowed transport.
 * Move assignment is disabled so replacing an owner cannot invalidate that borrow.
 */
struct SearchDependencies {
    SearchDependencies(std::unique_ptr<HttpTransport> http, std::unique_ptr<SearchEngine> search)
        : transport(std::move(http)), engine(std::move(search)) {}

    SearchDependencies(SearchDependencies &&) noexcept = default;
    SearchDependencies &operator=(SearchDependencies &&) = delete;
    SearchDependencies(const SearchDependencies &) = delete;
    SearchDependencies &operator=(const SearchDependencies &) = delete;

    std::unique_ptr<HttpTransport> transport;
    std::unique_ptr<SearchEngine> engine;
};

SearchDependencies composeSearch();

} /* namespace octopus::tool::web_search */
