#include <catch2/catch_test_macros.hpp>

#include "notification_center/version.hpp"

TEST_CASE("Version strings are populated") {
    REQUIRE_FALSE(nc::version().empty());
    REQUIRE(nc::sqlite_version().starts_with("3."));
}
