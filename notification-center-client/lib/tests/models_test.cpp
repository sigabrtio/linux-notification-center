#include <catch2/catch_test_macros.hpp>

#include "notification_center_client/models.hpp"

TEST_CASE("NotificationStatus round-trips through the server's strings") {
    CHECK(ncc::to_string(ncc::NotificationStatus::kOpen) == "OPEN");
    CHECK(ncc::to_string(ncc::NotificationStatus::kDismissed) == "DISMISSED");
    CHECK(ncc::to_string(ncc::NotificationStatus::kClosedByApp) == "CLOSED_BY_APP");
    CHECK(ncc::all_notification_statuses().size() == 5);
    for (auto status : ncc::all_notification_statuses()) {
        CHECK(ncc::status_from_string(ncc::to_string(status)) == status);
    }
}

TEST_CASE("status_from_string ignores case and rejects unknown values") {
    CHECK(ncc::status_from_string("open") == ncc::NotificationStatus::kOpen);
    CHECK(ncc::status_from_string("Dismissed") == ncc::NotificationStatus::kDismissed);
    CHECK(ncc::status_from_string("closed_by_app") == ncc::NotificationStatus::kClosedByApp);
    CHECK_FALSE(ncc::status_from_string("").has_value());
    CHECK_FALSE(ncc::status_from_string("closed").has_value());
}

TEST_CASE("Every ErrorKind has a description") {
    for (auto kind : {ncc::ErrorKind::kNoSocketPath, ncc::ErrorKind::kConnection, ncc::ErrorKind::kServer,
                      ncc::ErrorKind::kProtocol}) {
        CHECK_FALSE(ncc::to_string(kind).empty());
        CHECK(ncc::to_string(kind) != "unknown error");
    }
}
