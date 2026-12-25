#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "notification_center/notification.hpp"

namespace {

    // The table as first released (schema version 0), spelled out so the migration tests keep
    // testing that exact starting point even if notifications_schema() changes.
    constexpr const char* kVersion0Schema = R"sql(
        CREATE TABLE notifications (
            id         INTEGER PRIMARY KEY AUTOINCREMENT,
            dbus_id    INTEGER NOT NULL,
            app_name   TEXT    NOT NULL,
            summary    TEXT    NOT NULL,
            body       TEXT    NOT NULL,
            created_at INTEGER NOT NULL,
            status     TEXT    NOT NULL CHECK (status IN ('OPEN', 'DISMISSED'))
        );
    )sql";

    constexpr const char* kBus = "bus-1";
    constexpr const char* kServer = ":1.2";

    // A notification from app ":1.10" with this serial; the server gave it dbus_id = serial.
    nc::Notification make_notification(std::uint64_t serial, std::int64_t created_at, std::string summary) {
        nc::Notification n;
        n.bus_id = kBus;
        n.sender_id = ":1.10";
        n.serial = serial;
        n.server_name = kServer;
        n.dbus_id = static_cast<std::uint32_t>(serial);
        n.app_name = "test-app";
        n.summary = std::move(summary);
        n.body = "body";
        n.created_at = created_at;
        return n;
    }

    // A database at the current schema version.
    struct TestDb {
        nc::SqliteWrapper db{":memory:", nc::notifications_schema()};
        nc::NotificationRepository repo{db};
        TestDb() { nc::upgrade_notifications_schema(db); }
    };

    const std::vector<nc::NotificationStatus> kAll = nc::all_notification_statuses();

    std::int64_t count(nc::SqliteWrapper& db, const std::string& sql) {
        auto rows =
            db.query<std::int64_t>(sql, [](nc::Statement& stmt) { return sqlite3_column_int64(stmt.get(), 0); }, {});
        REQUIRE(rows.is_ok());
        return rows.get_ok().at(0);
    }

    std::vector<nc::NotificationStatus> history_statuses(const nc::Notification& n) {
        std::vector<nc::NotificationStatus> statuses;
        for (const auto& change : n.status_history) {
            statuses.push_back(change.status);
        }
        return statuses;
    }

}  // namespace

using nc::NotificationStatus;

TEST_CASE("A recorded notification keeps every field and starts OPEN with one history entry") {
    TestDb t;
    auto n = make_notification(9, 100, "summary");
    n.replaces_id = 0;
    n.app_icon = "mail-unread";
    n.actions = {"default", "Open", "reply", "Reply"};
    n.hints = R"({"desktop-entry":"org.kde.discover","urgency":1})";
    n.expire_timeout = 5000;

    const nc::RecordResult recorded = t.repo.record_notification(n);
    CHECK_FALSE(recorded.replaced);
    CHECK(recorded.id == 1);

    const auto listed = t.repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(listed.size() == 1);
    const auto& stored = listed[0];
    CHECK(stored.id == 1);
    CHECK(stored.bus_id == kBus);
    CHECK(stored.sender_id == ":1.10");
    CHECK(stored.serial == 9);
    CHECK(stored.server_name == kServer);
    CHECK(stored.dbus_id == 9);
    CHECK(stored.app_icon == "mail-unread");
    CHECK(stored.actions == std::vector<std::string>{"default", "Open", "reply", "Reply"});
    CHECK(nc::string_hint(stored, "desktop-entry") == "org.kde.discover");
    CHECK(stored.expire_timeout == 5000);
    CHECK(stored.created_at == 100);
    CHECK(stored.updated_at == 100);
    CHECK(stored.status == NotificationStatus::kOpen);
    REQUIRE(stored.status_history.size() == 1);
    CHECK(stored.status_history[0].status == NotificationStatus::kOpen);
    CHECK(stored.status_history[0].changed_at == 100);
}

TEST_CASE("Ids are short and increasing") {
    TestDb t;
    CHECK(t.repo.record_notification(make_notification(9, 100, "a")).id == 1);
    CHECK(t.repo.record_notification(make_notification(10, 100, "b")).id == 2);
    CHECK(t.repo.record_notification(make_notification(11, 100, "c")).id == 3);
}

TEST_CASE("A replacement updates the existing row") {
    TestDb t;
    const auto first = t.repo.record_notification(make_notification(9, 100, "Downloading: 10%"));

    // The app sends Notify again with replaces_id = 9: a new call (serial 12), same dbus_id.
    auto update = make_notification(12, 160, "Downloading: 80%");
    update.dbus_id = 9;
    update.replaces_id = 9;
    const auto second = t.repo.record_notification(update);

    CHECK(second.replaced);
    CHECK(second.id == first.id);
    const auto listed = t.repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].summary == "Downloading: 80%");
    CHECK(listed[0].replaces_id == 9);
    CHECK(listed[0].serial == 9);        // Identity stays that of the first call.
    CHECK(listed[0].created_at == 100);  // Still sorted by when it first appeared.
    CHECK(listed[0].updated_at == 160);
    CHECK(listed[0].status_history.size() == 1);  // Still OPEN: no new history.

    SECTION("a replacement brings a closed notification back as OPEN") {
        REQUIRE(t.repo.record_close(kBus, kServer, 9, NotificationStatus::kExpired));
        update.serial = 13;
        update.created_at = 200;
        t.repo.record_notification(update);
        const auto again = t.repo.list_notifications_by_status(kAll, 0, 10).at(0);
        CHECK(again.status == NotificationStatus::kOpen);
        CHECK(history_statuses(again) == std::vector<NotificationStatus>{NotificationStatus::kOpen,
                                                                         NotificationStatus::kExpired,
                                                                         NotificationStatus::kOpen});
    }
}

TEST_CASE("A portal notification replaces an open one with the same content") {
    TestDb t;
    const auto first = t.repo.record_portal_notification(make_notification(1, 100, "Sync successful"));
    CHECK_FALSE(first.replaced);

    auto again = make_notification(2, 200, "Sync successful");
    again.app_icon = "new-icon";
    const auto second = t.repo.record_portal_notification(again);
    CHECK(second.replaced);
    CHECK(second.id == first.id);

    // Also one left open by an earlier login.
    auto next_login = make_notification(3, 300, "Sync successful");
    next_login.bus_id = "bus-2";
    CHECK(t.repo.record_portal_notification(next_login).id == first.id);

    const auto stored = t.repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(stored.size() == 1);
    CHECK(stored[0].server_name == nc::kPortalServerName);
    CHECK(stored[0].bus_id == kBus);
    CHECK(stored[0].serial == 1);
    CHECK(stored[0].created_at == 300);  // It counts as the latest.
    CHECK(stored[0].updated_at == 300);
    CHECK(history_statuses(stored[0]) == std::vector{nc::NotificationStatus::kOpen});

    // Any difference in app, title or body makes another notification, wherever the text is split.
    auto other_app = make_notification(4, 400, "Sync successful");
    other_app.app_name = "other-app";
    CHECK_FALSE(t.repo.record_portal_notification(other_app).replaced);
    auto other_body = make_notification(5, 400, "Sync successful");
    other_body.body = "other";
    CHECK_FALSE(t.repo.record_portal_notification(other_body).replaced);
    auto shifted = make_notification(6, 400, "Sync successfulb");
    shifted.body = "ody";
    CHECK_FALSE(t.repo.record_portal_notification(shifted).replaced);
    CHECK(count(t.db, "SELECT COUNT(*) FROM notifications") == 4);
}

TEST_CASE("A dismissed portal notification stays, and the next one with its content is new") {
    TestDb t;
    std::vector<std::int64_t> ids;
    for (std::uint64_t serial = 1; serial <= 3; ++serial) {
        const auto recorded = t.repo.record_portal_notification(
            make_notification(serial, 100 * static_cast<std::int64_t>(serial), "Sync successful"));
        CHECK_FALSE(recorded.replaced);
        ids.push_back(recorded.id);
        if (serial < 3) {
            REQUIRE(t.repo.dismiss(recorded.id, std::nullopt)->dismissed == 1);
        }
    }
    CHECK(ids == std::vector<std::int64_t>{1, 2, 3});
    CHECK(t.repo.list_notifications_by_status({nc::NotificationStatus::kDismissed}, 0, 10).size() == 2);
    const auto open = t.repo.list_notifications_by_status({nc::NotificationStatus::kOpen}, 0, 10);
    REQUIRE(open.size() == 1);
    CHECK(open[0].id == 3);
}

TEST_CASE("The same dbus_id from another server or another session is a different notification") {
    TestDb t;
    t.repo.record_notification(make_notification(9, 100, "first"));

    auto after_restart = make_notification(20, 200, "plasmashell restarted, counter reset");
    after_restart.dbus_id = 9;
    after_restart.server_name = ":1.99";
    CHECK_FALSE(t.repo.record_notification(after_restart).replaced);

    auto next_login = make_notification(9, 300, "same sender name, serial and dbus_id, new bus");
    next_login.bus_id = "bus-2";
    CHECK_FALSE(t.repo.record_notification(next_login).replaced);

    CHECK(t.repo.list_notifications_by_status(kAll, 0, 10).size() == 3);
}

TEST_CASE("A failed record leaves nothing behind") {
    TestDb t;
    t.repo.record_notification(make_notification(9, 100, "first"));
    // The same Notify call again (same bus, sender, serial) with a different dbus_id breaks the
    // primary key: the insert fails, and the transaction keeps its history row out too.
    auto duplicate = make_notification(9, 100, "duplicate call");
    duplicate.dbus_id = 77;
    CHECK_THROWS_AS(t.repo.record_notification(duplicate), std::runtime_error);
    CHECK(count(t.db, "SELECT COUNT(*) FROM notifications") == 1);
    CHECK(count(t.db, "SELECT COUNT(*) FROM status_history") == 1);
}

TEST_CASE("Close reasons map to statuses") {
    CHECK(nc::status_for_close_reason(1) == NotificationStatus::kExpired);
    CHECK(nc::status_for_close_reason(2) == NotificationStatus::kDismissed);
    CHECK(nc::status_for_close_reason(3) == NotificationStatus::kClosedByApp);
    CHECK(nc::status_for_close_reason(4) == NotificationStatus::kClosedUndefined);
    CHECK(nc::status_for_close_reason(99) == NotificationStatus::kClosedUndefined);
}

TEST_CASE("record_close sets the status of the matching open notification") {
    TestDb t;
    const auto id = t.repo.record_notification(make_notification(9, 100, "summary")).id;
    t.repo.record_notification(make_notification(10, 100, "other"));

    CHECK(t.repo.record_close(kBus, kServer, 9, NotificationStatus::kClosedByApp) == std::optional<std::int64_t>(id));
    const auto closed = t.repo.list_notifications_by_status({NotificationStatus::kClosedByApp}, 0, 10);
    REQUIRE(closed.size() == 1);
    CHECK(closed[0].id == id);
    CHECK(history_statuses(closed[0]) ==
          std::vector<NotificationStatus>{NotificationStatus::kClosedByApp, NotificationStatus::kOpen});
    CHECK(closed[0].status_history[0].changed_at > 0);

    SECTION("only an OPEN notification is changed") {
        CHECK_FALSE(t.repo.record_close(kBus, kServer, 9, NotificationStatus::kExpired));
        // Dismissed in the app first: the popup timing out afterwards does not undo that.
        const auto other = t.repo.list_notifications_by_status({NotificationStatus::kOpen}, 0, 10).at(0).id;
        REQUIRE(t.repo.update_status(other, NotificationStatus::kDismissed));
        CHECK_FALSE(t.repo.record_close(kBus, kServer, 10, NotificationStatus::kExpired));
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kDismissed}, 0, 10).size() == 1);
    }

    SECTION("it matches on bus, server and dbus_id together") {
        CHECK_FALSE(t.repo.record_close(kBus, kServer, 12345, NotificationStatus::kDismissed));
        CHECK_FALSE(t.repo.record_close(kBus, ":1.99", 10, NotificationStatus::kDismissed));
        CHECK_FALSE(t.repo.record_close("bus-2", kServer, 10, NotificationStatus::kDismissed));
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kOpen}, 0, 10).size() == 1);
    }
}

TEST_CASE("update_status reports unknown ids and records only real changes") {
    TestDb t;
    const auto id = t.repo.record_notification(make_notification(9, 100, "summary")).id;

    CHECK_FALSE(t.repo.update_status(999, NotificationStatus::kDismissed));
    CHECK(t.repo.update_status(id, NotificationStatus::kOpen));  // Already OPEN: nothing changes.
    CHECK(t.repo.update_status(id, NotificationStatus::kDismissed));

    const auto stored = t.repo.list_notifications_by_status(kAll, 0, 10).at(0);
    CHECK(stored.status == NotificationStatus::kDismissed);
    CHECK(history_statuses(stored) ==
          std::vector<NotificationStatus>{NotificationStatus::kDismissed, NotificationStatus::kOpen});
}

TEST_CASE("batch_update_status sets each listed notification's status") {
    TestDb t;
    std::vector<std::int64_t> ids;  // Newest last: serials 1..4.
    for (std::uint64_t i = 1; i <= 4; ++i) {
        ids.push_back(
            t.repo.record_notification(make_notification(i, 100 + static_cast<std::int64_t>(i), "summary")).id);
    }
    REQUIRE(t.repo.update_status(ids[0], NotificationStatus::kDismissed));

    SECTION("only notifications whose status changes are counted; unknown ids are ignored") {
        CHECK(t.repo
                  .batch_update_status({{ids[3], NotificationStatus::kDismissed, std::nullopt},
                                        {ids[2], NotificationStatus::kDismissed, std::nullopt},
                                        {ids[0], NotificationStatus::kDismissed, std::nullopt},
                                        {999999, NotificationStatus::kDismissed, std::nullopt}})
                  .updated == 2);
        const auto still_open = t.repo.list_notifications_by_status({NotificationStatus::kOpen}, 0, 10);
        REQUIRE(still_open.size() == 1);
        CHECK(still_open[0].id == ids[1]);
        // Each change got a history entry.
        CHECK(count(t.db, "SELECT COUNT(*) FROM status_history WHERE status = 'DISMISSED'") == 3);
    }

    SECTION("one batch can move notifications both ways") {
        CHECK(t.repo
                  .batch_update_status({{ids[0], NotificationStatus::kOpen, std::nullopt},
                                        {ids[3], NotificationStatus::kClosedByApp, std::nullopt}})
                  .updated == 2);
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kOpen}, 0, 10).size() == 3);
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kClosedByApp}, 0, 10).at(0).id == ids[3]);
    }

    SECTION("the last entry for a repeated id wins") {
        CHECK(t.repo
                  .batch_update_status({{ids[3], NotificationStatus::kDismissed, std::nullopt},
                                        {ids[3], NotificationStatus::kOpen, std::nullopt}})
                  .updated == 0);
        CHECK(t.repo
                  .batch_update_status({{ids[3], NotificationStatus::kOpen, std::nullopt},
                                        {ids[3], NotificationStatus::kDismissed, std::nullopt}})
                  .updated == 1);
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kDismissed}, 0, 10).size() == 2);
    }

    SECTION("an empty batch changes nothing") {
        CHECK(t.repo.batch_update_status({}).updated == 0);
        CHECK(t.repo.list_notifications_by_status({NotificationStatus::kOpen}, 0, 10).size() == 3);
    }
}

TEST_CASE("Listing filters by a set of statuses, newest first") {
    TestDb t;
    const auto open = t.repo.record_notification(make_notification(1, 100, "open")).id;
    const auto dismissed = t.repo.record_notification(make_notification(2, 300, "dismissed")).id;
    const auto expired = t.repo.record_notification(make_notification(3, 200, "expired")).id;
    REQUIRE(t.repo.update_status(dismissed, NotificationStatus::kDismissed));
    REQUIRE(t.repo.record_close(kBus, kServer, 3, NotificationStatus::kExpired));

    const auto unread =
        t.repo.list_notifications_by_status({NotificationStatus::kOpen, NotificationStatus::kExpired}, 0, 10);
    REQUIRE(unread.size() == 2);
    CHECK(unread[0].id == expired);  // created_at 200 before 100.
    CHECK(unread[1].id == open);

    const auto all = t.repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(all.size() == 3);
    CHECK(all[0].id == dismissed);
    CHECK(all[1].id == expired);
    CHECK(all[2].id == open);

    CHECK(t.repo.list_notifications_by_status({}, 0, 10).empty());
}

TEST_CASE("offset and limit page through notifications, not history rows") {
    TestDb t;
    for (std::uint64_t i = 0; i < 5; ++i) {
        const auto id =
            t.repo.record_notification(make_notification(i, 100 + static_cast<std::int64_t>(i), "summary")).id;
        // Extra history entries must not eat into the page size.
        REQUIRE(t.repo.update_status(id, NotificationStatus::kDismissed));
        REQUIRE(t.repo.update_status(id, NotificationStatus::kOpen));
    }

    auto page1 = t.repo.list_notifications_by_status(kAll, 0, 2);
    auto page2 = t.repo.list_notifications_by_status(kAll, 2, 2);
    auto page3 = t.repo.list_notifications_by_status(kAll, 4, 2);
    REQUIRE(page1.size() == 2);
    REQUIRE(page2.size() == 2);
    REQUIRE(page3.size() == 1);
    CHECK(page1[0].serial == 4);
    CHECK(page2[0].serial == 2);
    CHECK(page3[0].serial == 0);
    CHECK(page1[0].status_history.size() == 3);

    // A huge limit (beyond int64) must not wrap around to a negative LIMIT.
    CHECK(t.repo.list_notifications_by_status(kAll, 0, UINT64_MAX).size() == 5);
}

TEST_CASE("delete_by_status deletes those statuses and their history") {
    TestDb t;
    for (std::uint64_t i = 1; i <= 4; ++i) {
        t.repo.record_notification(make_notification(i, 100, "summary"));
    }
    REQUIRE(t.repo.record_close(kBus, kServer, 1, NotificationStatus::kDismissed));
    REQUIRE(t.repo.record_close(kBus, kServer, 2, NotificationStatus::kClosedByApp));
    REQUIRE(t.repo.record_close(kBus, kServer, 3, NotificationStatus::kExpired));

    CHECK(t.repo.delete_by_status({NotificationStatus::kDismissed, NotificationStatus::kClosedByApp}, std::nullopt) ==
          2);
    const auto left = t.repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(left.size() == 2);
    CHECK(count(t.db, "SELECT COUNT(*) FROM status_history") == 3);  // 2 OPEN + 1 EXPIRED.
    CHECK(t.repo.delete_by_status({NotificationStatus::kDismissed}, std::nullopt) == 0);
    CHECK(t.repo.delete_by_status({}, std::nullopt) == 0);
}

TEST_CASE("Every status can be stored: the schema's CHECK matches the enum") {
    TestDb t;
    const auto id = t.repo.record_notification(make_notification(1, 100, "summary")).id;
    for (const NotificationStatus status : nc::all_notification_statuses()) {
        INFO(nc::to_string(status));
        REQUIRE(t.repo.update_status(id, status));
        CHECK(t.repo.list_notifications_by_status({status}, 0, 10).size() == 1);
        CHECK(nc::status_from_string(nc::to_string(status)) == status);
    }
}

TEST_CASE("Hints give the desktop entry and the icon to show") {
    nc::Notification n;
    n.app_icon = "app-icon";
    CHECK(nc::effective_icon(n) == "app-icon");
    CHECK(nc::string_hint(n, "desktop-entry").empty());

    n.hints = R"({"desktop-entry": "org.kde.discover", "image-path": "file:///tmp/a.png", "urgency": 1})";
    CHECK(nc::string_hint(n, "desktop-entry") == "org.kde.discover");
    CHECK(nc::string_hint(n, "urgency").empty());  // Not a string.
    CHECK(nc::effective_icon(n) == "file:///tmp/a.png");

    n.hints = R"({"image_path": "mail-unread"})";  // The deprecated spelling.
    CHECK(nc::effective_icon(n) == "mail-unread");
    n.hints = "not json";
    CHECK(nc::effective_icon(n) == "app-icon");
}

TEST_CASE("Text with embedded quotes and unicode is stored verbatim") {
    TestDb t;
    t.repo.record_notification(make_notification(1, 100, "it's \"quoted\" — ✓"));
    CHECK(t.repo.list_notifications_by_status(kAll, 0, 1).at(0).summary == "it's \"quoted\" — ✓");
}

TEST_CASE("Hostile text is stored as data, not executed") {
    TestDb t;
    const std::string hostile = "x', 0, 'OPEN'); DROP TABLE notifications; --";
    t.repo.record_notification(make_notification(1, 100, hostile));
    CHECK(t.repo.list_notifications_by_status(kAll, 0, 1).at(0).summary == hostile);
}

TEST_CASE("Database errors are thrown as std::runtime_error") {
    nc::SqliteWrapper db(":memory:", "");  // No tables.
    nc::NotificationRepository repo(db);

    CHECK_THROWS_AS(repo.record_notification(make_notification(1, 100, "summary")), std::runtime_error);
    CHECK_THROWS_AS(repo.record_close(kBus, kServer, 1, NotificationStatus::kDismissed), std::runtime_error);
    CHECK_THROWS_AS(repo.update_status(1, NotificationStatus::kDismissed), std::runtime_error);
    CHECK_THROWS_AS(repo.list_notifications_by_status(kAll, 0, 10), std::runtime_error);
}

TEST_CASE("Upgrading old databases keeps their rows, and is repeatable") {
    nc::SqliteWrapper db(":memory:", kVersion0Schema);
    REQUIRE(db.update("INSERT INTO notifications (dbus_id, app_name, summary, body, created_at, status) VALUES "
                      "(7, 'old-app', 'from before', '', 50, 'OPEN'), "
                      "(7, 'old-app', 'same dbus_id, other session', '', 60, 'DISMISSED')",
                      {})
                .is_ok());
    SECTION("from version 1, with icon fields") {
        REQUIRE(
            db.update(
                  "ALTER TABLE notifications ADD COLUMN app_icon TEXT NOT NULL DEFAULT '';"
                  "ALTER TABLE notifications ADD COLUMN desktop_entry TEXT NOT NULL DEFAULT '';"
                  "UPDATE notifications SET app_icon = 'mail-unread', desktop_entry = 'org.kde.kmail2' WHERE id = 1;"
                  "PRAGMA user_version = 1;",
                  {})
                .is_ok());
    }

    nc::upgrade_notifications_schema(db);
    nc::upgrade_notifications_schema(db);  // Already current: nothing to do, no error.

    nc::NotificationRepository repo(db);
    const auto all = repo.list_notifications_by_status(kAll, 0, 10);
    REQUIRE(all.size() == 2);
    const auto& old = all[1];
    CHECK(old.id == 1);
    CHECK(old.summary == "from before");
    CHECK(old.status == NotificationStatus::kOpen);
    CHECK(history_statuses(old) == std::vector<NotificationStatus>{NotificationStatus::kOpen});
    CHECK(history_statuses(all[0]) ==
          std::vector<NotificationStatus>{NotificationStatus::kDismissed, NotificationStatus::kOpen});
    CHECK(old.bus_id == "migrated");
    CHECK(old.dbus_id == 7);
    // Old rows have no D-Bus identity: a close for dbus_id 7 today must not match them.
    CHECK_FALSE(repo.record_close("migrated", "migrated", 7, NotificationStatus::kDismissed));
    if (old.app_icon == "mail-unread") {  // The version 1 section.
        CHECK(nc::string_hint(old, "desktop-entry") == "org.kde.kmail2");
    }
    // The apps table is filled in from the stored notifications.
    const auto apps = repo.list_apps();
    REQUIRE(apps.size() == 1);
    CHECK(apps[0].app_name == "old-app");
    CHECK(apps[0].total == 2);
    CHECK(apps[0].open == 1);
    CHECK(apps[0].first_seen_at == 50);
    CHECK(apps[0].last_seen_at == 60);
    if (old.app_icon == "mail-unread") {
        CHECK(apps[0].app_icon == "mail-unread");
        CHECK(apps[0].desktop_entry == "org.kde.kmail2");
    } else {
        CHECK(apps[0].app_icon.empty());
        CHECK(apps[0].desktop_entry.empty());
    }

    // New notifications continue after the old ids.
    CHECK(repo.record_notification(make_notification(1, 100, "new")).id == 3);

    const auto version = db.query<std::int64_t>(
        "PRAGMA user_version", [](nc::Statement& stmt) { return sqlite3_column_int64(stmt.get(), 0); }, {});
    REQUIRE(version.is_ok());
    CHECK(version.get_ok() == std::vector<std::int64_t>{3});
}

TEST_CASE("A filter narrows listing and counting by status and creation time") {
    TestDb t;
    // Created at 100, 200, 300, 400; the one at 300 dismissed.
    for (std::uint64_t serial = 1; serial <= 4; ++serial) {
        t.repo.record_notification(
            make_notification(serial, static_cast<std::int64_t>(serial) * 100, "n" + std::to_string(serial)));
    }
    REQUIRE(t.repo.update_status(3, nc::NotificationStatus::kDismissed));
    const auto summaries = [](const std::vector<nc::Notification>& list) {
        std::vector<std::string> result;
        for (const auto& n : list) {
            result.push_back(n.summary);
        }
        return result;
    };
    const std::vector<nc::NotificationStatus> open{nc::NotificationStatus::kOpen};

    SECTION("no bounds: every notification with the statuses") {
        const nc::NotificationFilter filter{open, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
        CHECK(summaries(t.repo.list_notifications(filter, 0, 10)) == std::vector<std::string>{"n4", "n2", "n1"});
        CHECK(t.repo.count_notifications(filter) == 3);
    }

    SECTION("the lower bound is inclusive, the upper exclusive") {
        const nc::NotificationFilter filter{kAll, 200, 400, std::nullopt, std::nullopt};
        CHECK(summaries(t.repo.list_notifications(filter, 0, 10)) == std::vector<std::string>{"n3", "n2"});
        CHECK(t.repo.count_notifications(filter) == 2);
    }

    SECTION("one bound alone") {
        CHECK(t.repo.count_notifications(nc::NotificationFilter{kAll, 300, std::nullopt, std::nullopt, std::nullopt}) ==
              2);
        CHECK(t.repo.count_notifications(nc::NotificationFilter{kAll, std::nullopt, 300, std::nullopt, std::nullopt}) ==
              2);
    }

    SECTION("the count covers every page, not the one listed") {
        const nc::NotificationFilter filter{kAll, std::nullopt, std::nullopt, std::nullopt, std::nullopt};
        CHECK(t.repo.list_notifications(filter, 1, 2).size() == 2);
        CHECK(t.repo.count_notifications(filter) == 4);
    }

    SECTION("an empty range or status list matches nothing") {
        CHECK(t.repo.count_notifications(nc::NotificationFilter{kAll, 400, 400, std::nullopt, std::nullopt}) == 0);
        CHECK(t.repo.count_notifications(
                  nc::NotificationFilter{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt}) == 0);
        CHECK(t.repo
                  .list_notifications(
                      nc::NotificationFilter{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt}, 0, 10)
                  .empty());
    }

    SECTION("read_consistently runs its reads and commits") {
        std::uint64_t total = 0;
        t.repo.read_consistently([&] {
            total = t.repo.count_notifications(
                nc::NotificationFilter{kAll, std::nullopt, std::nullopt, std::nullopt, std::nullopt});
        });
        CHECK(total == 4);
        // Not left inside a transaction: a write still works.
        CHECK(t.repo.update_status(1, nc::NotificationStatus::kDismissed));
    }
}

TEST_CASE("Dismissing sets unread notifications DISMISSED and reports which were open") {
    TestDb t;
    const auto open = t.repo.record_notification(make_notification(1, 100, "open")).id;
    const auto expired = t.repo.record_notification(make_notification(2, 200, "expired")).id;
    const auto closed_by_app = t.repo.record_notification(make_notification(3, 300, "closed by app")).id;
    REQUIRE(t.repo.record_close(kBus, kServer, 2, nc::NotificationStatus::kExpired));
    REQUIRE(t.repo.record_close(kBus, kServer, 3, nc::NotificationStatus::kClosedByApp));
    const auto status_of = [&](std::int64_t id) {
        for (const auto& n : t.repo.list_notifications_by_status(kAll, 0, 100)) {
            if (n.id == id) {
                return n.status;
            }
        }
        FAIL("no notification " << id);
        return nc::NotificationStatus::kOpen;
    };
    const std::vector<nc::ShownNotification> first_popup{{kBus, kServer, 1}};

    SECTION("one at a time") {
        const auto first = t.repo.dismiss(open, std::nullopt);
        REQUIRE(first.has_value());
        CHECK(first->dismissed == 1);
        CHECK(first->were_open == first_popup);

        const auto second = t.repo.dismiss(expired, std::nullopt);
        REQUIRE(second.has_value());
        CHECK(second->dismissed == 1);
        CHECK(second->were_open.empty());  // Its popup is already gone.

        const auto handled = t.repo.dismiss(closed_by_app, std::nullopt);  // Not unread: it keeps how it ended.
        REQUIRE(handled.has_value());
        CHECK(handled->dismissed == 0);
        CHECK(status_of(closed_by_app) == nc::NotificationStatus::kClosedByApp);

        const auto again = t.repo.dismiss(open, std::nullopt);  // Already dismissed: no change, no history.
        REQUIRE(again.has_value());
        CHECK(again->dismissed == 0);
        CHECK(!t.repo.dismiss(999, std::nullopt).has_value());

        CHECK(status_of(open) == nc::NotificationStatus::kDismissed);
        CHECK(status_of(expired) == nc::NotificationStatus::kDismissed);
        for (const auto& n : t.repo.list_notifications_by_status(kAll, 0, 100)) {
            if (n.id == open) {
                CHECK(history_statuses(n) == std::vector<nc::NotificationStatus>{nc::NotificationStatus::kDismissed,
                                                                                 nc::NotificationStatus::kOpen});
            }
        }
    }

    SECTION("by filter") {
        const auto late = t.repo.record_notification(make_notification(4, 400, "late")).id;

        // Created before 250: "open" and "expired", not "late".
        const nc::Dismissal before = t.repo.dismiss_matching(
            nc::NotificationFilter{{nc::NotificationStatus::kOpen, nc::NotificationStatus::kExpired},
                                   std::nullopt,
                                   250,
                                   std::nullopt,
                                   std::nullopt});
        CHECK(before.dismissed == 2);
        CHECK(before.were_open == first_popup);
        CHECK(status_of(late) == nc::NotificationStatus::kOpen);

        // Handled statuses in the filter match nothing: only "late" is left to dismiss.
        const nc::Dismissal rest = t.repo.dismiss_matching(
            nc::NotificationFilter{kAll, std::nullopt, std::nullopt, std::nullopt, std::nullopt});
        CHECK(rest.dismissed == 1);
        CHECK(rest.were_open == std::vector<nc::ShownNotification>{{kBus, kServer, 4}});
        CHECK(status_of(closed_by_app) == nc::NotificationStatus::kClosedByApp);

        CHECK(
            t.repo.dismiss_matching(nc::NotificationFilter{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt})
                .dismissed == 0);
    }
}

TEST_CASE("Status changes can require that the content is what the client saw") {
    TestDb t;
    const auto kept = t.repo.record_notification(make_notification(1, 100, "download 40%")).id;
    const auto other = t.repo.record_notification(make_notification(2, 110, "other")).id;
    // The app replaces notification 1 at 150: same row, new content, updated_at 150.
    auto replacement = make_notification(1, 150, "download failed");
    replacement.serial = 3;
    REQUIRE(t.repo.record_notification(replacement).replaced);
    const auto status_of = [&](std::int64_t id) {
        for (const auto& n : t.repo.list_notifications_by_status(kAll, 0, 100)) {
            if (n.id == id) {
                return n.status;
            }
        }
        FAIL("no notification " << id);
        return nc::NotificationStatus::kOpen;
    };

    SECTION("dismiss") {
        const auto stale = t.repo.dismiss(kept, 100);  // The client still showed "download 40%".
        REQUIRE(stale.has_value());
        CHECK(stale->conflict);
        CHECK(stale->dismissed == 0);
        CHECK(status_of(kept) == nc::NotificationStatus::kOpen);

        const auto current = t.repo.dismiss(kept, 150);
        REQUIRE(current.has_value());
        CHECK(!current->conflict);
        CHECK(current->dismissed == 1);
        CHECK(!t.repo.dismiss(999, 150).has_value());  // Unknown id: still nullopt, not a conflict.
    }

    SECTION("batch_update_status is all or nothing") {
        const auto stale = t.repo.batch_update_status(
            {{other, NotificationStatus::kDismissed, 110}, {kept, NotificationStatus::kDismissed, 100}});
        CHECK(stale.conflicts == std::vector<std::int64_t>{kept});
        CHECK(stale.updated == 0);
        CHECK(status_of(other) == nc::NotificationStatus::kOpen);  // Not applied either.

        // Current values, or no value (no check), apply.
        const auto current = t.repo.batch_update_status(
            {{other, NotificationStatus::kDismissed, std::nullopt}, {kept, NotificationStatus::kDismissed, 150}});
        CHECK(current.conflicts.empty());
        CHECK(current.updated == 2);
    }

    SECTION("a filter can leave out notifications replaced since") {
        const nc::Dismissal dismissal =
            t.repo.dismiss_matching(nc::NotificationFilter{kAll, std::nullopt, std::nullopt, 150, std::nullopt});
        CHECK(dismissal.dismissed == 1);  // Only "other" (updated_at 110).
        CHECK(status_of(kept) == nc::NotificationStatus::kOpen);
        CHECK(t.repo.count_notifications(nc::NotificationFilter{kAll, std::nullopt, std::nullopt, 150, std::nullopt}) ==
              1);
    }
}

TEST_CASE("Every notification records its app, with its latest icon and counts") {
    TestDb t;
    const auto from = [](std::uint64_t serial, std::int64_t created_at, const std::string& app, const std::string& icon,
                         const std::string& hints) {
        auto n = make_notification(serial, created_at, "s" + std::to_string(serial));
        n.app_name = app;
        n.app_icon = icon;
        n.hints = hints;
        return n;
    };
    t.repo.record_notification(from(1, 100, "Mail", "mail-unread", R"({"desktop-entry":"org.kde.kmail2"})"));
    t.repo.record_notification(from(2, 200, "Mail", "", "{}"));  // No icon: the stored one stays.
    t.repo.record_notification(from(3, 150, "discord", "discord", "{}"));
    t.repo.record_notification(from(4, 160, "Alpha", "", "{}"));
    REQUIRE(t.repo.record_close(kBus, kServer, 3, NotificationStatus::kExpired));

    auto apps = t.repo.list_apps();
    REQUIRE(apps.size() == 3);
    // Alphabetical, ignoring case.
    CHECK(apps[0].app_name == "Alpha");
    CHECK(apps[1].app_name == "discord");
    CHECK(apps[2].app_name == "Mail");
    const nc::AppSummary& mail = apps[2];
    CHECK(mail.app_icon == "mail-unread");
    CHECK(mail.desktop_entry == "org.kde.kmail2");
    CHECK(mail.first_seen_at == 100);
    CHECK(mail.last_seen_at == 200);
    CHECK(mail.total == 2);
    CHECK(mail.open == 2);
    CHECK(mail.expired == 0);
    CHECK(apps[1].expired == 1);
    CHECK(apps[1].open == 0);
    CHECK(apps[0].app_icon.empty());

    SECTION("a new icon or desktop entry replaces the stored one; an older notification doesn't move last_seen back") {
        t.repo.record_notification(from(5, 50, "Mail", "mail-new", R"({"desktop-entry":"org.kde.kmail3"})"));
        apps = t.repo.list_apps();
        CHECK(apps[2].app_icon == "mail-new");
        CHECK(apps[2].desktop_entry == "org.kde.kmail3");
        CHECK(apps[2].last_seen_at == 200);
        CHECK(apps[2].first_seen_at == 100);
        CHECK(apps[2].total == 3);
    }

    SECTION("a replacement updates the app too") {
        auto replacement = from(1, 300, "Mail", "mail-replaced", "{}");
        REQUIRE(t.repo.record_notification(replacement).replaced);
        apps = t.repo.list_apps();
        CHECK(apps[2].app_icon == "mail-replaced");
        CHECK(apps[2].last_seen_at == 300);
        CHECK(apps[2].total == 2);
    }

    SECTION("an app whose history was cleared stays listed, with no notifications") {
        REQUIRE(t.repo.update_status(4, NotificationStatus::kDismissed));
        CHECK(t.repo.delete_by_status({NotificationStatus::kDismissed}, std::string("Alpha")) == 1);
        apps = t.repo.list_apps();
        REQUIRE(apps.size() == 3);
        CHECK(apps[0].app_name == "Alpha");
        CHECK(apps[0].total == 0);
    }
}

TEST_CASE("A filter can name an app") {
    TestDb t;
    for (std::uint64_t serial = 1; serial <= 5; ++serial) {
        auto n = make_notification(serial, 100 + static_cast<std::int64_t>(serial), "s" + std::to_string(serial));
        n.app_name = serial % 2 == 0 ? "even" : "odd";  // odd: 1, 3, 5; even: 2, 4.
        t.repo.record_notification(n);
    }
    const auto only = [](const std::string& app) {
        return nc::NotificationFilter{kAll, std::nullopt, std::nullopt, std::nullopt, app};
    };

    SECTION("listing and counting") {
        const auto odd = t.repo.list_notifications(only("odd"), 0, 10);
        REQUIRE(odd.size() == 3);
        CHECK(odd[0].summary == "s5");  // Newest first.
        CHECK(odd[2].summary == "s1");
        CHECK(t.repo.count_notifications(only("even")) == 2);
        CHECK(t.repo.count_notifications(only("none")) == 0);
        CHECK(t.repo.count_notifications(only("ODD")) == 0);  // Exact match.
        CHECK(t.repo.list_notifications(only("odd"), 1, 1).at(0).summary == "s3");
    }

    SECTION("dismissing and deleting only that app's") {
        const nc::Dismissal dismissal = t.repo.dismiss_matching(only("even"));
        CHECK(dismissal.dismissed == 2);
        CHECK(t.repo.count_notifications(nc::NotificationFilter{
                  {NotificationStatus::kOpen}, std::nullopt, std::nullopt, std::nullopt, std::nullopt}) == 3);
        REQUIRE(t.repo.update_status(1, NotificationStatus::kDismissed));  // An odd one.
        CHECK(t.repo.delete_by_status({NotificationStatus::kDismissed}, std::string("even")) == 2);
        CHECK(t.repo.count_notifications(only("even")) == 0);
        CHECK(t.repo.count_notifications(only("odd")) == 3);  // Its dismissed one stays.
    }
}
