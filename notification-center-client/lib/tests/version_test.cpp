#include <catch2/catch_test_macros.hpp>

#include "notification_center_client/version.hpp"

TEST_CASE("Client version is populated") {
    REQUIRE_FALSE(ncc::version().empty());
}
