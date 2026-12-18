#include "octopus/daemon/resume_monitor.hpp"

#include <catch2/catch_test_macros.hpp>
#include <chrono>

using namespace std::chrono_literals;

TEST_CASE("Resume detector reports each increase in suspended time once", "[resume]") {
    octopus::daemon::ResumeDetector detector;
    CHECK_FALSE(detector.observe(std::nullopt));
    CHECK_FALSE(detector.observe(3s));
    CHECK_FALSE(detector.observe(3002ms));
    CHECK_FALSE(detector.observe(2998ms));
    CHECK_FALSE(detector.observe(3099ms));
    CHECK(detector.observe(3100ms));
    CHECK_FALSE(detector.observe(std::nullopt));
    CHECK_FALSE(detector.observe(3100ms));
    CHECK_FALSE(detector.observe(3101ms));
    CHECK(detector.observe(5s));
    CHECK_FALSE(detector.observe(5s));
}
