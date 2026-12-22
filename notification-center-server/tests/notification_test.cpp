#include <catch2/catch_test_macros.hpp>

#include "notification_center/notification.hpp"

TEST_CASE("NotificationStatus round-trips through strings") {
    using nc::NotificationStatus;
    REQUIRE(nc::all_notification_statuses().size() == 5);
    for (auto status : nc::all_notification_statuses()) {
        REQUIRE(nc::status_from_string(nc::to_string(status)) == status);
    }
    CHECK(nc::to_string(NotificationStatus::kClosedByApp) == "CLOSED_BY_APP");
}

TEST_CASE("Unknown status strings are rejected") {
    REQUIRE_FALSE(nc::status_from_string("open").has_value());
    REQUIRE_FALSE(nc::status_from_string("").has_value());
}

TEST_CASE("New notifications default to OPEN") {
    nc::Notification n;
    REQUIRE(n.status == nc::NotificationStatus::kOpen);
}
