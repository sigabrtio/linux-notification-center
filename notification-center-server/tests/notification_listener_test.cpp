// End-to-end test of NotifyInterfaceListener and PortalListener on a private dbus-daemon:
//   client --Notify--> fake notification server --reply(id)--> client
//   listener (monitor) sees both and stores the notification.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <stdlib.h>
#include <systemd/sd-bus.h>

#include <nlohmann/json.hpp>
#include "dbus_test_util.hpp"

#include "notification_center/listener.hpp"
#include "notification_center/notification.hpp"

namespace {

    using namespace std::chrono_literals;
    using nc_test::connect;
    using nc_test::send_notification;
    using nc_test::wait_until;

    std::vector<nc::Notification> open_notifications(nc::NotificationRepository& repository) {
        return repository.list_notifications_by_status({nc::NotificationStatus::kOpen}, 0, 100);
    }

    std::vector<nc::Notification> all_notifications(nc::NotificationRepository& repository) {
        return repository.list_notifications_by_status(nc::all_notification_statuses(), 0, 100);
    }

    // Both listeners, as the server runs them.
    struct Listeners {
        nc::NotifyInterfaceListener notify;
        nc::PortalListener portal;

        explicit Listeners(const nc::NotificationRepository& repository) : notify(repository), portal(repository) {}

        void open() {
            notify.open();
            portal.open();
        }

        void close() {
            notify.close();
            portal.close();
        }
    };

}  // namespace

TEST_CASE("Listener stores notifications sent on the session bus") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }

    nc_test::PrivateBus private_bus;
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus.address().c_str(), 1);
    nc_test::FakeNotificationServer server(private_bus.address());

    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationRepository repository(db);
    Listeners listener(repository);
    listener.open();

    sd_bus* client = connect(private_bus.address());

    SECTION("a notification is stored with the id the server assigned") {
        const auto before = std::chrono::system_clock::now();
        REQUIRE(send_notification(client, "mail", "New message", "Hello there") == 42);

        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        const auto stored = open_notifications(repository).at(0);
        CHECK(stored.id != 0);
        CHECK(stored.dbus_id == 42);
        CHECK(stored.app_name == "mail");
        CHECK(stored.summary == "New message");
        CHECK(stored.body == "Hello there");
        CHECK(stored.status == nc::NotificationStatus::kOpen);
        CHECK(stored.created_at >= std::chrono::duration_cast<std::chrono::seconds>(before.time_since_epoch()).count());
        // Identity: the bus's id (32 hex digits), the app's connection and its call's serial;
        // and the server that answered.
        CHECK(stored.bus_id.size() == 32);
        CHECK(stored.sender_id.rfind(":1.", 0) == 0);
        CHECK(stored.serial > 0);
        CHECK(stored.server_name.rfind(":1.", 0) == 0);
        CHECK(stored.server_name != stored.sender_id);
        CHECK(stored.status_history.size() == 1);
    }

    SECTION("every Notify argument is stored, with hints as JSON") {
        REQUIRE(nc_test::send_rich_notification(client) == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        const auto stored = open_notifications(repository).at(0);
        CHECK(stored.app_icon == "mail-unread");
        CHECK(stored.actions == std::vector<std::string>{"default", "Open"});
        CHECK(stored.expire_timeout == 5000);
        const auto hints = nlohmann::json::parse(stored.hints);
        CHECK(hints.at("urgency") == 2);
        CHECK(hints.at("category") == "email.arrived");
        CHECK(hints.at("x") == -5);
        CHECK(hints.at("resident") == true);
        // The pixels are left out; only their size is kept.
        CHECK(hints.at("image-data") == nlohmann::json::parse(R"([2, 2, 6, false, 8, 3, {"bytes": 12}])"));
        CHECK(hints.at("x-nested") == nlohmann::json::parse(R"({"tags": ["a", "b"]})"));
    }

    SECTION("a replacement updates the stored notification instead of adding one") {
        REQUIRE(send_notification(client, "downloads", "Downloading: 10%", "") == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        REQUIRE(nc_test::send_replacement(client, 42, "downloads", "Downloading: 90%") == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).at(0).summary == "Downloading: 90%"; }, 5s));
        const auto stored = all_notifications(repository);
        REQUIRE(stored.size() == 1);
        CHECK(stored[0].replaces_id == 42);
    }

    SECTION("NotificationClosed sets the status the reason stands for") {
        REQUIRE(send_notification(client, "a", "will expire", "") == 42);
        REQUIRE(send_notification(client, "b", "will be dismissed", "") == 43);
        REQUIRE(send_notification(client, "c", "app will close it", "") == 44);
        REQUIRE(send_notification(client, "d", "stays open", "") == 45);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 4; }, 5s));

        server.close_notification(42, 1);
        server.close_notification(43, 2);
        server.close_notification(44, 3);
        server.close_notification(999, 2);  // Never seen: ignored.
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));

        const auto status_of = [&](std::uint32_t dbus_id) {
            for (const auto& n : all_notifications(repository)) {
                if (n.dbus_id == dbus_id) {
                    return n.status;
                }
            }
            return nc::NotificationStatus::kOpen;
        };
        REQUIRE(wait_until([&] { return status_of(44) == nc::NotificationStatus::kClosedByApp; }, 5s));
        CHECK(status_of(42) == nc::NotificationStatus::kExpired);
        CHECK(status_of(43) == nc::NotificationStatus::kDismissed);
        CHECK(status_of(45) == nc::NotificationStatus::kOpen);
        CHECK(all_notifications(repository).size() == 4);
        for (const auto& n : all_notifications(repository)) {
            CHECK(n.status_history.size() == (n.dbus_id == 45 ? 1u : 2u));
        }
    }

    SECTION("the app icon and desktop-entry hint are stored") {
        REQUIRE(nc_test::send_notification_with_icon(client, "Discover", "Updates", "system-software-update",
                                                     "org.kde.discover", true, nullptr) == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        const auto stored = open_notifications(repository).at(0);
        CHECK(stored.app_icon == "system-software-update");
        CHECK(nc::string_hint(stored, "desktop-entry") == "org.kde.discover");
        CHECK(stored.summary == "Updates");
    }

    SECTION("an image-path hint takes the place of app_icon") {
        REQUIRE(nc_test::send_notification_with_icon(client, "mail", "with image", "ignored-icon", nullptr, true,
                                                     "mail-unread") == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        const auto stored = open_notifications(repository).at(0);
        CHECK(stored.app_icon == "ignored-icon");            // Stored as sent...
        CHECK(nc::effective_icon(stored) == "mail-unread");  // ...but the hint is what to show.
    }

    SECTION("a missing or malformed desktop-entry hint still stores the notification") {
        REQUIRE(nc_test::send_notification_with_icon(client, "a", "no hint", "", nullptr, true, nullptr) == 42);
        REQUIRE(nc_test::send_notification_with_icon(client, "b", "int hint", "", "ignored", false, nullptr) == 43);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 2; }, 5s));
        for (const auto& n : open_notifications(repository)) {
            CHECK(nc::string_hint(n, "desktop-entry").empty());
        }
    }

    SECTION("several notifications are all stored") {
        REQUIRE(send_notification(client, "a", "first", "") == 42);
        REQUIRE(send_notification(client, "b", "second", "") == 43);
        REQUIRE(send_notification(client, "c", "third", "") == 44);

        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 3; }, 5s));
        std::vector<std::uint32_t> ids;
        for (const auto& n : open_notifications(repository)) {
            ids.push_back(n.dbus_id);
        }
        std::sort(ids.begin(), ids.end());
        CHECK(ids == std::vector<std::uint32_t>{42, 43, 44});
    }

    SECTION("a notification the server rejects is not stored") {
        REQUIRE(send_notification(client, "x", "reject", "") == 0);
        REQUIRE(send_notification(client, "x", "accepted", "") ==
                42);  // Marker: once this arrives, the reject was processed.

        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        std::this_thread::sleep_for(100ms);
        const auto stored = open_notifications(repository);
        REQUIRE(stored.size() == 1);
        CHECK(stored.at(0).summary == "accepted");
    }

    SECTION("close stops listening and can be called twice") {
        listener.close();
        listener.close();
        REQUIRE(send_notification(client, "x", "after close", "") == 42);
        std::this_thread::sleep_for(200ms);
        CHECK(open_notifications(repository).empty());
    }

    SECTION("open twice throws") {
        CHECK_THROWS_AS(listener.notify.open(), std::logic_error);
        CHECK_THROWS_AS(listener.portal.open(), std::logic_error);
    }

    sd_bus_flush_close_unref(client);
    listener.close();
}

TEST_CASE("Listener stores what the portal passes to the desktop") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }

    nc_test::PrivateBus private_bus;
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus.address().c_str(), 1);
    nc_test::FakeNotificationServer server(private_bus.address());
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationRepository repository(db);
    sd_bus* client = connect(private_bus.address());

    SECTION("under the app's name, apart from Notify") {
        // An app whose desktop file gives its name.
        const std::filesystem::path data = std::filesystem::temp_directory_path() / "nc-listener-test-data";
        std::filesystem::create_directories(data / "applications");
        std::ofstream(data / "applications" / "clion_clion.desktop") << "[Desktop Entry]\nName=CLion\n";
        setenv("XDG_DATA_DIRS", data.c_str(), 1);

        Listeners listener(repository);
        listener.open();
        REQUIRE(nc_test::send_portal_notification(client, "clion_clion", "sync-1", "Sync project", "Sync successful"));
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 1; }, 5s));
        const auto stored = open_notifications(repository).at(0);
        CHECK(stored.app_name == "CLion");
        CHECK(stored.app_icon == "dialog-information");
        CHECK(stored.summary == "Sync project");
        CHECK(stored.body == "Sync successful");
        CHECK(stored.server_name == nc::kPortalServerName);
        CHECK(nc::string_hint(stored, "desktop-entry") == "clion_clion");
        CHECK(nc::string_hint(stored, "x-portal-id") == "sync-1");

        // The same content under another id replaces it; other content under the same id does not.
        REQUIRE(nc_test::send_portal_notification(client, "clion_clion", "sync-2", "Sync project", "Sync successful"));
        REQUIRE(nc_test::send_portal_notification(client, "clion_clion", "sync-2", "Sync project", "Sync failed"));
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 2; }, 5s));

        // Notify is recorded as well, and its closes do not touch the portal's.
        REQUIRE(send_notification(client, "mail", "New message", "") == 42);
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 3; }, 5s));
        for (const auto& n : open_notifications(repository)) {
            server.close_notification(n.dbus_id, 1);
        }
        REQUIRE(wait_until([&] { return open_notifications(repository).size() == 2; }, 5s));
        std::this_thread::sleep_for(100ms);
        CHECK(open_notifications(repository).size() == 2);
        listener.close();
        std::filesystem::remove_all(data);
    }

    sd_bus_flush_close_unref(client);
}

TEST_CASE("open throws when the session bus is unreachable") {
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/nc-test-bus", 1);
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationRepository repository(db);
    Listeners listener(repository);
    CHECK_THROWS_AS(listener.notify.open(), std::runtime_error);
    CHECK_THROWS_AS(listener.portal.open(), std::runtime_error);
}

TEST_CASE("Losing the bus is reported, closing is not") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }
    auto private_bus = std::make_unique<nc_test::PrivateBus>();
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus->address().c_str(), 1);
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationRepository repository(db);
    std::atomic<int> lost = 0;
    Listeners listener(repository);
    listener.notify.on_bus_lost([&lost] { ++lost; });
    listener.portal.on_bus_lost([&lost] { ++lost; });
    listener.open();

    SECTION("closed") {
        listener.close();
        CHECK(lost == 0);
    }
    SECTION("lost") {
        private_bus.reset();
        CHECK(wait_until([&] { return lost == 2; }, 5s));
        listener.close();  // Still safe.
        CHECK(lost == 2);
    }
}
