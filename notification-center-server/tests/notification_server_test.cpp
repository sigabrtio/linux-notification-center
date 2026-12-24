// End-to-end test of NotificationCenterServer: notifications go in through a private session bus
// and come out of the HTTP/JSON API on a Unix socket.
#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "dbus_test_util.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/server.hpp"
#include "notification_center/version.hpp"

namespace {

    using namespace std::chrono_literals;
    using nlohmann::json;

    // A fresh directory under /tmp (short, since socket paths are limited to 108 bytes).
    class TempDir {
    public:
        TempDir() {
            char dir_template[] = "/tmp/nc-sock-XXXXXX";
            if (mkdtemp(dir_template) == nullptr) {
                throw std::runtime_error("mkdtemp failed");
            }
            path_ = dir_template;
        }
        ~TempDir() {
            std::error_code ignored;
            std::filesystem::remove_all(path_, ignored);
        }
        std::string file(const std::string& name) const { return path_ + "/" + name; }

    private:
        std::string path_;
    };

    httplib::Client api_client(const std::string& socket_path) {
        httplib::Client client(socket_path);
        client.set_address_family(AF_UNIX);
        client.set_connection_timeout(2s);
        client.set_read_timeout(5s);
        return client;
    }

    json get_json(httplib::Client& client, const std::string& path, int expected_status) {
        auto res = client.Get(path);
        REQUIRE(res);
        CHECK(res->status == expected_status);
        CHECK(res->get_header_value("Content-Type") == "application/json");
        return json::parse(res->body);
    }

    // Leaves a socket file at path with nobody listening, as a crashed server would.
    void leave_stale_socket(const std::string& path) {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        REQUIRE(::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        ::close(fd);
    }

}  // namespace

TEST_CASE("Server serves notifications from the bus over its Unix socket") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }

    nc_test::PrivateBus private_bus;
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus.address().c_str(), 1);
    nc_test::FakeNotificationServer notification_server(private_bus.address());
    sd_bus* app = nc_test::connect(private_bus.address());

    TempDir dir;
    const std::string socket_path = dir.file("api.sock");
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationCenterServer server(db, socket_path, nc::MonitorConfig());
    server.start();
    auto client = api_client(socket_path);

    SECTION("ping reports the version") {
        const auto body = get_json(client, "/v1/ping", 200);
        CHECK(body == json{{"status", "ok"}, {"version", nc::version()}});
    }

    SECTION("a notification sent on the bus is listed") {
        REQUIRE(nc_test::send_notification(app, "mail", "New message", "Hello there") == 42);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 1; },
                                    5s));

        const auto n = get_json(client, "/v1/notifications?status=open", 200).at(0);
        CHECK(n.at("id").get<std::int64_t>() > 0);
        CHECK(n.at("dbus_id") == 42);
        CHECK(n.at("app_name") == "mail");
        CHECK(n.at("summary") == "New message");
        CHECK(n.at("body") == "Hello there");
        CHECK(n.at("created_at").get<std::int64_t>() > 0);
        CHECK(n.at("status") == "OPEN");
        CHECK(n.at("app_icon") == "");
        CHECK(n.at("desktop_entry") == "");
        // Identity and every Notify argument.
        CHECK(n.at("bus_id").get<std::string>().size() == 32);
        CHECK(n.at("sender_id").get<std::string>().rfind(":1.", 0) == 0);
        CHECK(n.at("serial").get<std::uint64_t>() > 0);
        CHECK(n.at("server_name").get<std::string>().rfind(":1.", 0) == 0);
        CHECK(n.at("replaces_id") == 0);
        CHECK(n.at("actions") == json::array());
        CHECK(n.at("hints") == json::object());
        CHECK(n.at("expire_timeout") == -1);
        CHECK(n.at("updated_at") == n.at("created_at"));
        const auto history = n.at("status_history");
        REQUIRE(history.size() == 1);
        CHECK(history.at(0).at("status") == "OPEN");
        CHECK(history.at(0).at("changed_at") == n.at("created_at"));
    }

    SECTION("statuses filter as a set, newest first, with each status history") {
        for (const char* summary : {"expires", "dismissed in the app", "stays open"}) {
            REQUIRE(nc_test::send_notification(app, "app", summary, "") != 0);
        }
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 3; },
                                    5s));
        notification_server.close_notification(42, 1);  // "expires"
        const auto by_summary = [&](const char* summary) {
            for (const auto& n : get_json(client, "/v1/notifications", 200)) {
                if (n.at("summary") == summary) {
                    return n;
                }
            }
            return json();
        };
        const auto dismissed_id = by_summary("dismissed in the app").at("id").get<std::int64_t>();
        REQUIRE(client.Post("/v1/notifications/" + std::to_string(dismissed_id) + "/dismiss"));
        REQUIRE(nc_test::wait_until([&] { return by_summary("expires").at("status") == "EXPIRED"; }, 5s));

        const auto unread = get_json(client, "/v1/notifications?status=open,expired", 200);
        REQUIRE(unread.size() == 2);
        CHECK(unread.at(0).at("summary") == "stays open");  // Newest first.
        CHECK(unread.at(1).at("summary") == "expires");
        CHECK(get_json(client, "/v1/notifications?status=open&status=expired", 200) == unread);  // Repeated works too.
        CHECK(get_json(client, "/v1/notifications", 200).size() == 3);                           // No status: all.

        const auto history = by_summary("dismissed in the app").at("status_history");
        REQUIRE(history.size() == 2);
        CHECK(history.at(0).at("status") == "DISMISSED");  // Newest first.
        CHECK(history.at(1).at("status") == "OPEN");
    }

    SECTION("dismissing closes the popup, and the server's answer leaves it dismissed") {
        REQUIRE(nc_test::send_notification(app, "app", "to dismiss", "") == 42);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 1; },
                                    5s));
        const auto id = get_json(client, "/v1/notifications", 200).at(0).at("id").get<std::int64_t>();

        auto res = client.Post("/v1/notifications/" + std::to_string(id) + "/dismiss");
        REQUIRE(res);
        CHECK(res->status == 204);
        REQUIRE(nc_test::wait_until([&] { return notification_server.close_calls() == std::vector<std::uint32_t>{42}; },
                                    5s));

        // The server answers with NotificationClosed(42, 3) before it handles this Notify, and
        // the listener sees them in that order: once this one is listed, the close was seen too.
        REQUIRE(nc_test::send_notification(app, "app", "later", "") == 43);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications", 200).size() == 2; }, 5s));
        const auto dismissed = get_json(client, "/v1/notifications?status=dismissed", 200);
        REQUIRE(dismissed.size() == 1);
        CHECK(dismissed.at(0).at("id") == id);  // Not CLOSED_BY_APP.
        CHECK(dismissed.at(0).at("status_history").size() == 2);
    }

    SECTION("an empty app_name means the app without a name, not every app") {
        for (const char* name : {"", "named"}) {
            REQUIRE(nc_test::send_notification(app, name, "hello", "") != 0);
        }
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications", 200).size() == 2; }, 5s));
        const json unnamed = get_json(client, "/v1/notifications?app_name=", 200);
        REQUIRE(unnamed.size() == 1);
        CHECK(unnamed.at(0).at("app_name") == "");

        auto res = client.Post("/v1/notifications/dismiss?app_name=", "", "text/plain");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"dismissed", 1}});
        REQUIRE(client.Post("/v1/notifications/dismiss", "", "text/plain"));
        res = client.Delete("/v1/notifications?status=dismissed&app_name=");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"deleted", 1}});
        CHECK(get_json(client, "/v1/notifications", 200).size() == 1);
    }

    SECTION("bulk dismiss covers unread notifications up to a cutoff, closing the open ones") {
        for (const char* summary : {"open 1", "expires", "open 2"}) {
            REQUIRE(nc_test::send_notification(app, "app", summary, "") != 0);
        }
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 3; },
                                    5s));
        notification_server.close_notification(43, 1);  // "expires"
        REQUIRE(nc_test::wait_until(
            [&] { return get_json(client, "/v1/notifications?status=expired", 200).size() == 1; }, 5s));
        const auto newest = get_json(client, "/v1/notifications", 200).at(0).at("created_at").get<std::int64_t>();

        // Nothing created before the oldest: nothing dismissed.
        auto res =
            client.Post("/v1/notifications/dismiss?created_at_lt=" + std::to_string(newest - 100), "", "text/plain");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(json::parse(res->body) == json{{"dismissed", 0}});

        // Only handled statuses can't be asked for.
        res = client.Post("/v1/notifications/dismiss?status=open,dismissed", "", "text/plain");
        REQUIRE(res);
        CHECK(res->status == 400);

        // Up to just past the newest: all three; only the two open ones had popups to close.
        res = client.Post("/v1/notifications/dismiss?status=open,expired&created_at_lt=" + std::to_string(newest + 1),
                          "", "text/plain");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(json::parse(res->body) == json{{"dismissed", 3}});
        CHECK(get_json(client, "/v1/notifications?status=dismissed", 200).size() == 3);
        REQUIRE(nc_test::wait_until([&] { return notification_server.close_calls().size() == 2; }, 5s));
        auto closed = notification_server.close_calls();
        std::sort(closed.begin(), closed.end());
        CHECK(closed == std::vector<std::uint32_t>{42, 44});
    }

    SECTION("popups from an earlier login are never closed") {
        // Same server name and id as the live notification below, but another bus: closing it
        // would close the live one.
        nc::NotificationRepository repository(db);
        nc::Notification earlier;
        earlier.bus_id = "earlier-login";
        earlier.sender_id = ":1.10";
        earlier.serial = 1;
        earlier.dbus_id = 42;
        earlier.app_name = "app";
        earlier.summary = "from yesterday";
        earlier.created_at = 1;

        REQUIRE(nc_test::send_notification(app, "app", "today", "") == 42);
        REQUIRE(nc_test::send_notification(app, "app", "today too", "") == 43);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 2; },
                                    5s));
        const auto today = get_json(client, "/v1/notifications?status=open", 200);  // Newest first.
        earlier.server_name = today.at(0).at("server_name").get<std::string>();
        const auto earlier_id = repository.record_notification(earlier).id;

        for (const std::int64_t id :
             {earlier_id, today.at(1).at("id").get<std::int64_t>(), today.at(0).at("id").get<std::int64_t>()}) {
            auto res = client.Post("/v1/notifications/" + std::to_string(id) + "/dismiss");
            REQUIRE(res);
            CHECK(res->status == 204);
        }
        // Calls arrive in the order sent: once 43's is in, any for the earlier login would be too.
        REQUIRE(nc_test::wait_until(
            [&] {
                const auto calls = notification_server.close_calls();
                return !calls.empty() && calls.back() == 43;
            },
            5s));
        CHECK(notification_server.close_calls() == std::vector<std::uint32_t>{42, 43});
        CHECK(get_json(client, "/v1/notifications?status=dismissed", 200).size() == 3);
    }

    SECTION("a stale updated_at is a 409 and changes nothing") {
        REQUIRE(nc_test::send_notification(app, "app", "download 40%", "") == 42);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 1; },
                                    5s));
        const auto n = get_json(client, "/v1/notifications", 200).at(0);
        const auto id = std::to_string(n.at("id").get<std::int64_t>());
        const auto seen = n.at("updated_at").get<std::int64_t>();
        const auto stale = std::to_string(seen - 1);  // As if the app replaced it after the client looked.

        auto res = client.Post("/v1/notifications/" + id + "/dismiss?updated_at=" + stale);
        REQUIRE(res);
        CHECK(res->status == 409);
        res = client.Patch(
            "/v1/notifications",
            json::array({{{"notification_id", n.at("id")}, {"status", "DISMISSED"}, {"updated_at", seen - 1}}}).dump(),
            "application/json");
        REQUIRE(res);
        CHECK(res->status == 409);
        CHECK(json::parse(res->body).at("conflicts") == json::array({n.at("id")}));
        res = client.Post("/v1/notifications/dismiss?updated_at_lt=" + std::to_string(seen), "", "text/plain");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"dismissed", 0}});
        CHECK(get_json(client, "/v1/notifications?status=open", 200).size() == 1);  // Still unread.
        CHECK(notification_server.close_calls().empty());

        res = client.Patch(
            "/v1/notifications",
            json::array({{{"notification_id", n.at("id")}, {"status", "EXPIRED"}, {"updated_at", "soon"}}}).dump(),
            "application/json");
        REQUIRE(res);
        CHECK(res->status == 400);

        res = client.Post("/v1/notifications/" + id + "/dismiss?updated_at=" + std::to_string(seen));
        REQUIRE(res);
        CHECK(res->status == 204);
        CHECK(get_json(client, "/v1/notifications?status=dismissed", 200).size() == 1);
    }

    SECTION("dismissing an unknown id is a 404") {
        auto res = client.Post("/v1/notifications/999/dismiss");
        REQUIRE(res);
        CHECK(res->status == 404);
        CHECK(json::parse(res->body).contains("error"));
    }

    SECTION("a batch status update changes exactly the notifications given") {
        for (const char* summary : {"one", "two", "three"}) {
            REQUIRE(nc_test::send_notification(app, "app", summary, "") != 0);
        }
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 3; },
                                    5s));
        const auto open = get_json(client, "/v1/notifications?status=open", 200);
        const json request = json::array({
            {{"notification_id", open.at(0).at("id")}, {"status", "DISMISSED"}},
            {{"notification_id", open.at(1).at("id")}, {"status", "dismissed"}},  // Case doesn't matter.
            {{"notification_id", open.at(2).at("id")}, {"status", "OPEN"}},       // Unchanged: not counted.
            {{"notification_id", 999999}, {"status", "DISMISSED"}},               // Unknown: ignored.
        });

        auto res = client.Patch("/v1/notifications", request.dump(), "application/json");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(json::parse(res->body) == json{{"updated", 2}});
        const auto left = get_json(client, "/v1/notifications?status=open", 200);
        REQUIRE(left.size() == 1);
        CHECK(left.at(0).at("id") == open.at(2).at("id"));

        // And back: a dismissed notification can be reopened.
        const json reopen = json::array({{{"notification_id", open.at(0).at("id")}, {"status", "OPEN"}}});
        res = client.Patch("/v1/notifications", reopen.dump(), "application/json");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"updated", 1}});
        CHECK(get_json(client, "/v1/notifications?status=open", 200).size() == 2);
    }

    SECTION("a batch status update rejects malformed bodies and changes nothing") {
        REQUIRE(nc_test::send_notification(app, "app", "keep me open", "") != 0);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 1; },
                                    5s));
        const auto id = get_json(client, "/v1/notifications?status=open", 200).at(0).at("id").get<std::int64_t>();
        const std::string valid = R"({"notification_id": )" + std::to_string(id) + R"(, "status": "DISMISSED"})";

        // Bodies that are not a list at all.
        for (const std::string& body : std::vector<std::string>{"", "not json", R"("x")", "5", valid}) {
            auto res = client.Patch("/v1/notifications", body, "application/json");
            REQUIRE(res);
            CHECK(res->status == 400);
            CHECK(json::parse(res->body).contains("error"));
        }
        // A bad entry after a valid one: nothing of a rejected batch is applied.
        for (const std::string bad :
             {R"("x")", "5", R"({"notification_id": "1", "status": "DISMISSED"})",
              R"({"notification_id": 1.5, "status": "DISMISSED"})", R"({"status": "DISMISSED"})",
              R"({"notification_id": 1})", R"({"notification_id": 1, "status": "ARCHIVED"})",
              R"({"notification_id": 1, "status": 1})"}) {
            auto res = client.Patch("/v1/notifications", "[" + valid + ", " + bad + "]", "application/json");
            REQUIRE(res);
            CHECK(res->status == 400);
            CHECK(json::parse(res->body).contains("error"));
        }

        json too_many = json::array();
        for (int i = 0; i < 1001; ++i) {
            too_many.push_back({{"notification_id", i}, {"status", "DISMISSED"}});
        }
        auto res = client.Patch("/v1/notifications", too_many.dump(), "application/json");
        REQUIRE(res);
        CHECK(res->status == 400);

        CHECK(get_json(client, "/v1/notifications?status=open", 200).size() == 1);
    }

    SECTION("delete clears dismissed notifications only") {
        REQUIRE(nc_test::send_notification(app, "app", "keep", "") != 0);
        REQUIRE(nc_test::send_notification(app, "app", "clear", "") != 0);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 2; },
                                    5s));
        const auto to_clear = get_json(client, "/v1/notifications?status=open", 200).at(0).at("id").get<std::int64_t>();
        REQUIRE(client.Post("/v1/notifications/" + std::to_string(to_clear) + "/dismiss"));

        // Unread notifications (open, expired) can't be deleted, and the status must be given.
        for (const std::string path : {"/v1/notifications", "/v1/notifications?status=open",
                                       "/v1/notifications?status=x", "/v1/notifications?status=dismissed,expired"}) {
            INFO(path);
            auto refused = client.Delete(path);
            REQUIRE(refused);
            CHECK(refused->status == 400);
        }

        auto res = client.Delete("/v1/notifications?status=dismissed,closed_by_app,closed_undefined");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(json::parse(res->body) == json{{"deleted", 1}});
        CHECK(get_json(client, "/v1/notifications?status=dismissed", 200).empty());
        const auto open = get_json(client, "/v1/notifications?status=open", 200);
        REQUIRE(open.size() == 1);
        CHECK(open.at(0).at("summary") == "keep");
    }

    SECTION("the apps list, and one app's notifications") {
        REQUIRE(nc_test::send_notification_with_icon(app, "Mail App", "first", "mail-unread", "org.kde.kmail2", true,
                                                     nullptr) != 0);
        REQUIRE(nc_test::send_notification(app, "Mail App", "second", "") != 0);
        REQUIRE(nc_test::send_notification(app, "beta", "b", "") != 0);
        REQUIRE(nc_test::send_notification(app, "Alpha/Two", "a", "") != 0);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications", 200).size() == 4; }, 5s));

        const auto apps = get_json(client, "/v1/apps", 200);
        REQUIRE(apps.size() == 3);
        CHECK(apps.at(0).at("app_name") == "Alpha/Two");  // Alphabetical, ignoring case.
        CHECK(apps.at(1).at("app_name") == "beta");
        const auto& mail = apps.at(2);
        CHECK(mail.at("app_name") == "Mail App");
        CHECK(mail.at("app_icon") == "mail-unread");  // The second sent none: the first's stays.
        CHECK(mail.at("desktop_entry") == "org.kde.kmail2");
        CHECK(mail.at("total") == 2);
        CHECK(mail.at("open") == 2);
        CHECK(mail.at("expired") == 0);
        CHECK(mail.at("first_seen_at").get<std::int64_t>() > 0);
        CHECK(mail.at("last_seen_at").get<std::int64_t>() >= mail.at("first_seen_at").get<std::int64_t>());

        // One app's notifications, by its URL-encoded name, newest first, paged, with the total.
        auto res = client.Get("/v1/notifications/Mail%20App?limit=1");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(res->get_header_value("X-Total-Count") == "2");
        const auto page = json::parse(res->body);
        REQUIRE(page.size() == 1);
        CHECK(page.at(0).at("summary") == "second");
        CHECK(get_json(client, "/v1/notifications/Mail%20App?offset=1", 200).at(0).at("summary") == "first");
        CHECK(get_json(client, "/v1/notifications/Alpha%2FTwo", 200).size() == 1);
        CHECK(get_json(client, "/v1/notifications/nobody", 200).empty());
        // Every status by default, and the usual filters.
        const auto first_id =
            get_json(client, "/v1/notifications/Mail%20App?offset=1", 200).at(0).at("id").get<std::int64_t>();
        REQUIRE(client.Post("/v1/notifications/" + std::to_string(first_id) + "/dismiss"));
        CHECK(get_json(client, "/v1/notifications/Mail%20App", 200).size() == 2);
        CHECK(get_json(client, "/v1/notifications/Mail%20App?status=open", 200).size() == 1);
        CHECK(get_json(client, "/v1/notifications?app_name=beta", 200).size() == 1);

        // Bulk dismiss and delete can name the app.
        res = client.Post("/v1/notifications/dismiss?app_name=Mail%20App", "", "text/plain");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"dismissed", 1}});
        CHECK(get_json(client, "/v1/notifications?status=open", 200).size() == 2);  // beta's and Alpha/Two's.
        res = client.Delete("/v1/notifications?status=dismissed&app_name=Mail%20App");
        REQUIRE(res);
        CHECK(json::parse(res->body) == json{{"deleted", 2}});
        const auto after = get_json(client, "/v1/apps", 200);
        REQUIRE(after.size() == 3);  // Still known, with nothing stored.
        CHECK(after.at(2).at("total") == 0);
    }

    SECTION("dismiss moves a notification from open to dismissed") {
        REQUIRE(nc_test::send_notification(app, "mail", "Read me", "") == 42);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 1; },
                                    5s));
        const auto id = get_json(client, "/v1/notifications?status=open", 200).at(0).at("id").get<std::int64_t>();

        auto res = client.Post("/v1/notifications/" + std::to_string(id) + "/dismiss");
        REQUIRE(res);
        CHECK(res->status == 204);

        CHECK(get_json(client, "/v1/notifications?status=open", 200).empty());
        const auto dismissed = get_json(client, "/v1/notifications?status=DISMISSED", 200);
        REQUIRE(dismissed.size() == 1);
        CHECK(dismissed.at(0).at("id") == id);
        CHECK(dismissed.at(0).at("status") == "DISMISSED");
    }

    SECTION("offset and limit page through results") {
        for (const char* summary : {"one", "two", "three"}) {
            REQUIRE(nc_test::send_notification(app, "app", summary, "") != 0);
        }
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications?status=open", 200).size() == 3; },
                                    5s));

        CHECK(get_json(client, "/v1/notifications?limit=2", 200).size() == 2);
        CHECK(get_json(client, "/v1/notifications?offset=2&limit=2", 200).size() == 1);
        CHECK(get_json(client, "/v1/notifications?offset=3", 200).empty());

        // Every page carries the total.
        auto res = client.Get("/v1/notifications?limit=2");
        REQUIRE(res);
        CHECK(res->get_header_value("X-Total-Count") == "3");

        // limit=0 counts without listing.
        res = client.Get("/v1/notifications?limit=0");
        REQUIRE(res);
        CHECK(res->status == 200);
        CHECK(nlohmann::json::parse(res->body).empty());
        CHECK(res->get_header_value("X-Total-Count") == "3");
    }

    SECTION("created_at bounds narrow the list and the total") {
        REQUIRE(nc_test::send_notification(app, "app", "now", "") != 0);
        REQUIRE(nc_test::wait_until([&] { return get_json(client, "/v1/notifications", 200).size() == 1; }, 5s));
        const auto created_at = get_json(client, "/v1/notifications", 200).at(0).at("created_at").get<std::int64_t>();
        const auto path = [](std::int64_t gte, std::int64_t lt) {
            return "/v1/notifications?created_at_gte=" + std::to_string(gte) + "&created_at_lt=" + std::to_string(lt);
        };

        CHECK(get_json(client, path(created_at, created_at + 1), 200).size() == 1);
        CHECK(get_json(client, path(created_at + 1, created_at + 100), 200).empty());  // gte is inclusive...
        CHECK(get_json(client, path(created_at - 100, created_at), 200).empty());      // ...lt is not.
        CHECK(get_json(client, "/v1/notifications?created_at_lt=" + std::to_string(created_at + 1), 200).size() == 1);
        auto res = client.Get(path(created_at + 1, created_at + 100));
        REQUIRE(res);
        CHECK(res->get_header_value("X-Total-Count") == "0");
    }

    SECTION("bad requests get 400 with a JSON error") {
        for (const char* path : {"/v1/notifications?status=bogus", "/v1/notifications?limit=abc",
                                 "/v1/notifications?created_at_gte=yesterday", "/v1/notifications?created_at_lt=1.5",
                                 "/v1/notifications?offset=-1", "/v1/notifications?limit=1001"}) {
            INFO(path);
            const auto body = get_json(client, path, 400);
            CHECK(body.contains("error"));
        }
    }

    SECTION("unknown routes get 404 with a JSON error") {
        const auto body = get_json(client, "/v1/nope", 404);
        CHECK(body.at("error") == "Not Found");
    }

    SECTION("the socket is private to the user") {
        struct stat st{};
        REQUIRE(::stat(socket_path.c_str(), &st) == 0);
        CHECK(S_ISSOCK(st.st_mode));
        CHECK((st.st_mode & 0777) == 0600);
    }

    SECTION("a second instance on the same socket is refused, and the first keeps working") {
        nc::NotificationCenterServer second(db, socket_path, nc::MonitorConfig());
        CHECK_THROWS_AS(second.start(), std::runtime_error);
        get_json(client, "/v1/ping", 200);
    }

    SECTION("start twice throws") {
        CHECK_THROWS_AS(server.start(), std::logic_error);
    }

    SECTION("stop removes the socket and can be called twice") {
        server.stop();
        server.stop();
        CHECK_FALSE(std::filesystem::exists(socket_path));
    }

    server.stop();
    sd_bus_flush_close_unref(app);
}

TEST_CASE("Server records only the sources its configuration enables") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }
    nc_test::PrivateBus private_bus;
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus.address().c_str(), 1);
    nc_test::FakeNotificationServer notification_server(private_bus.address());
    sd_bus* app = nc_test::connect(private_bus.address());
    TempDir dir;
    const std::string socket_path = dir.file("api.sock");
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);

    // Sends one notification each way and returns the summaries recorded.
    const auto recorded_with = [&](const nc::MonitorConfig& config, std::size_t expected) {
        nc::NotificationCenterServer server(db, socket_path, config);
        server.start();
        auto client = api_client(socket_path);
        nc_test::send_notification(app, "mail", "from notify", "");
        nc_test::send_portal_notification(app, "app", "1", "from portal", "");
        nc_test::wait_until([&] { return get_json(client, "/v1/notifications", 200).size() >= expected; }, 5s);
        std::this_thread::sleep_for(200ms);  // Anything that should not be recorded would be by now.
        std::set<std::string> summaries;
        for (const auto& n : get_json(client, "/v1/notifications", 200)) {
            summaries.insert(n.at("summary").get<std::string>());
        }
        server.stop();
        return summaries;
    };

    SECTION("both") {
        CHECK(recorded_with(nc::MonitorConfig::from_json("{}"), 2) ==
              std::set<std::string>{"from notify", "from portal"});
    }
    SECTION("notify only") {
        CHECK(recorded_with(nc::MonitorConfig::from_json(R"({"portal_enabled": false})"), 1) ==
              std::set<std::string>{"from notify"});
    }
    SECTION("portal only") {
        CHECK(recorded_with(nc::MonitorConfig::from_json(R"({"notify_enabled": false})"), 1) ==
              std::set<std::string>{"from portal"});
    }
    SECTION("neither: the API still works") {
        CHECK(recorded_with(nc::MonitorConfig::from_json(R"({"notify_enabled": false, "portal_enabled": false})"), 0)
                  .empty());
    }

    sd_bus_flush_close_unref(app);
}

TEST_CASE("Server replaces a stale socket but never a regular file") {
    if (!nc_test::dbus_daemon_available()) {
        SKIP("dbus-daemon is not installed");
    }
    nc_test::PrivateBus private_bus;
    setenv("DBUS_SESSION_BUS_ADDRESS", private_bus.address().c_str(), 1);
    TempDir dir;
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);

    SECTION("stale socket from a crashed run") {
        const std::string socket_path = dir.file("api.sock");
        leave_stale_socket(socket_path);

        nc::NotificationCenterServer server(db, socket_path, nc::MonitorConfig());
        server.start();
        auto client = api_client(socket_path);
        get_json(client, "/v1/ping", 200);
        server.stop();
    }

    SECTION("regular file in the way") {
        const std::string path = dir.file("not-a-socket");
        std::ofstream(path) << "keep me";

        nc::NotificationCenterServer server(db, path, nc::MonitorConfig());
        CHECK_THROWS_AS(server.start(), std::runtime_error);
        std::ifstream in(path);
        std::string content;
        std::getline(in, content);
        CHECK(content == "keep me");
    }
}

TEST_CASE("start fails cleanly when the session bus is unreachable") {
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/nc-test-bus", 1);
    TempDir dir;
    const std::string socket_path = dir.file("api.sock");
    nc::SqliteWrapper db(":memory:", nc::notifications_schema());
    nc::upgrade_notifications_schema(db);
    nc::NotificationCenterServer server(db, socket_path, nc::MonitorConfig());

    CHECK_THROWS_AS(server.start(), std::runtime_error);
    CHECK_FALSE(std::filesystem::exists(socket_path));
}

TEST_CASE("default_socket_path uses XDG_RUNTIME_DIR") {
    const char* saved = std::getenv("XDG_RUNTIME_DIR");
    const std::string original = saved != nullptr ? saved : "";

    setenv("XDG_RUNTIME_DIR", "/run/user/4242", 1);
    CHECK(nc::NotificationCenterServer::default_socket_path() == "/run/user/4242/notification-center.sock");
    unsetenv("XDG_RUNTIME_DIR");
    CHECK_THROWS_AS(nc::NotificationCenterServer::default_socket_path(), std::runtime_error);

    if (saved != nullptr) {
        setenv("XDG_RUNTIME_DIR", original.c_str(), 1);
    }
}
