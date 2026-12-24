// NotificationCenterClient against a fake HTTP server on a temporary Unix socket, so each test
// controls exactly what the "server" answers.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>

#include "notification_center_client/client.hpp"

namespace {

    using namespace std::chrono_literals;
    using Catch::Matchers::ContainsSubstring;

    class TempDir {
    public:
        TempDir() {
            char dir_template[] = "/tmp/ncc-http-XXXXXX";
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

    // What the fake server saw, for checking the requests the client sends.
    struct SeenRequest {
        std::string method;
        std::string path;
        httplib::Params params;
        std::string body;
    };

    // An httplib::Server on a Unix socket; tests register whatever handlers they need.
    class FakeApi {
    public:
        FakeApi() : socket_path_(dir_.file("api.sock")) {
            server_.set_address_family(AF_UNIX);
            server_.set_logger([this](const httplib::Request& req, const httplib::Response&) {
                std::lock_guard<std::mutex> guard(mutex_);
                seen_.push_back({req.method, req.path, req.params, req.body});
            });
        }
        ~FakeApi() {
            server_.stop();
            if (thread_.joinable()) {
                thread_.join();
            }
        }

        httplib::Server& server() { return server_; }

        void start() {
            REQUIRE(server_.bind_to_port(socket_path_, 80));
            thread_ = std::thread([this] { server_.listen_after_bind(); });
            server_.wait_until_ready();
        }

        const std::string& socket_path() const { return socket_path_; }

        std::vector<SeenRequest> seen() {
            std::lock_guard<std::mutex> guard(mutex_);
            return seen_;
        }

    private:
        TempDir dir_;
        std::string socket_path_;
        httplib::Server server_;
        std::thread thread_;
        std::mutex mutex_;
        std::vector<SeenRequest> seen_;
    };

    ncc::NotificationCenterClient client_for(const std::string& socket_path) {
        return ncc::NotificationCenterClient(socket_path, 500ms, 500ms);
    }

    void reply_json(httplib::Response& res, int status, const std::string& body) {
        res.status = status;
        res.set_content(body, "application/json");
    }

    // A listing: the body, and the total in the header as the daemon sends it.
    void reply_page(httplib::Response& res, const std::string& body, const std::string& total) {
        reply_json(res, 200, body);
        res.set_header("X-Total-Count", total);
    }

    constexpr const char* kTwoNotifications = R"([
        {"id": 7, "dbus_id": 54, "app_name": "mail", "summary": "New message", "body": "Hi",
         "created_at": 1797726808, "status": "EXPIRED", "app_icon": "mail-unread", "desktop_entry": "org.kde.kmail2",
         "updated_at": 1797726900, "hints": {"x-kde-urls": ["file:///home/u/report.pdf", 5], "urgency": 1},
         "status_history": [{"status": "EXPIRED", "changed_at": 1797726813}, {"status": "OPEN", "changed_at": 1797726808}]},
        {"id": 3, "dbus_id": 4294967295, "app_name": "chat", "summary": "Ping", "body": "",
         "created_at": 1797726000, "status": "DISMISSED"}
    ])";  // The second has no icon fields or history, as from a daemon older than them.

}  // namespace

TEST_CASE("ping returns the server's status and version") {
    FakeApi api;
    api.server().Get("/v1/ping", [](const httplib::Request&, httplib::Response& res) {
        reply_json(res, 200, R"({"status":"ok","version":"9.9.9"})");
    });
    api.start();

    const auto result = client_for(api.socket_path()).ping();
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == ncc::ServerInfo{"ok", "9.9.9"});
}

TEST_CASE("list_notifications sends the query and parses every field") {
    FakeApi api;
    api.server().Get("/v1/notifications",
                     [](const httplib::Request&, httplib::Response& res) { reply_page(res, kTwoNotifications, "57"); });
    api.start();

    const ncc::NotificationFilter filter{{ncc::NotificationStatus::kDismissed, ncc::NotificationStatus::kClosedByApp},
                                         1797600000,
                                         1797700000,
                                         1797800000,
                                         "Mail App"};
    const auto result = client_for(api.socket_path()).list_notifications(filter, 20, 10);
    REQUIRE(result.is_ok());
    CHECK(result.get_ok().total == 57);

    const auto& list = result.get_ok().notifications;
    REQUIRE(list.size() == 2);
    CHECK(list[0] == ncc::Notification{7,
                                       54,
                                       "mail",
                                       "New message",
                                       "Hi",
                                       1797726808,
                                       ncc::NotificationStatus::kExpired,
                                       "mail-unread",
                                       "org.kde.kmail2",
                                       1797726900,
                                       {{ncc::NotificationStatus::kExpired, 1797726813},
                                        {ncc::NotificationStatus::kOpen, 1797726808}},
                                       {"file:///home/u/report.pdf"}});  // The hint's non-string entry is skipped.
    CHECK(list[1].app_icon.empty());
    CHECK(list[1].status_history.empty());
    CHECK(list[1].updated_at == list[1].created_at);
    CHECK(list[1].desktop_entry.empty());
    CHECK(list[1].urls.empty());
    CHECK(list[1].dbus_id == 4294967295u);  // The full uint32 range survives.
    CHECK(list[1].status == ncc::NotificationStatus::kDismissed);

    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].method == "GET");
    CHECK(seen[0].path == "/v1/notifications");
    CHECK(seen[0].params.find("status")->second == "dismissed,closed_by_app");
    CHECK(seen[0].params.find("created_at_gte")->second == "1797600000");
    CHECK(seen[0].params.find("created_at_lt")->second == "1797700000");
    CHECK(seen[0].params.find("updated_at_lt")->second == "1797800000");
    CHECK(seen[0].params.find("app_name")->second == "Mail App");  // Encoded on the wire, decoded here.
    CHECK(seen[0].params.find("offset")->second == "20");
    CHECK(seen[0].params.find("limit")->second == "10");
}

TEST_CASE("A listing without a valid total is a protocol error") {
    FakeApi api;
    std::string total;  // Empty: no header at all.
    api.server().Get("/v1/notifications", [&total](const httplib::Request&, httplib::Response& res) {
        reply_json(res, 200, "[]");
        if (!total.empty()) {
            res.set_header("X-Total-Count", total);
        }
    });
    api.start();
    const auto client = client_for(api.socket_path());
    const ncc::NotificationFilter all{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt};

    for (const std::string value : {"", "-1", "12abc"}) {
        INFO(value);
        total = value;
        const auto result = client.list_notifications(all, 0, 10);
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kProtocol);
    }
}

TEST_CASE("An empty list is fine") {
    FakeApi api;
    api.server().Get("/v1/notifications",
                     [](const httplib::Request&, httplib::Response& res) { reply_page(res, "[]", "0"); });
    api.start();

    const auto result =
        client_for(api.socket_path())
            .list_notifications(ncc::NotificationFilter{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt}, 0,
                                50);
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == ncc::NotificationPage{{}, 0});
    // No statuses or bounds: no filter, so the server returns all of them.
    CHECK(api.seen().at(0).params.count("status") == 0);
    CHECK(api.seen().at(0).params.count("created_at_gte") == 0);
    CHECK(api.seen().at(0).params.count("created_at_lt") == 0);
}

TEST_CASE("dismiss posts to the notification's dismiss route") {
    FakeApi api;
    api.server().Post(R"(/v1/notifications/(\d+)/dismiss)",
                      [](const httplib::Request&, httplib::Response& res) { res.status = 204; });
    api.start();

    const auto client = client_for(api.socket_path());
    REQUIRE(client.dismiss(123, 456).is_ok());
    REQUIRE(client.dismiss(124, std::nullopt).is_ok());  // No check: no parameter.

    const auto seen = api.seen();
    REQUIRE(seen.size() == 2);
    CHECK(seen[0].method == "POST");
    CHECK(seen[0].path == "/v1/notifications/123/dismiss");
    CHECK(seen[0].params.find("updated_at")->second == "456");
    CHECK(seen[1].path == "/v1/notifications/124/dismiss");
    CHECK(seen[1].params.empty());
}

TEST_CASE("batch_update_status sends the id/status pairs and returns how many changed") {
    FakeApi api;
    api.server().Patch("/v1/notifications", [](const httplib::Request&, httplib::Response& res) {
        reply_json(res, 200, R"({"updated": 2})");
    });
    api.start();

    const auto result = client_for(api.socket_path())
                            .batch_update_status({{7, ncc::NotificationStatus::kDismissed, 99},
                                                  {3, ncc::NotificationStatus::kOpen, std::nullopt}});
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == 2);

    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].method == "PATCH");
    CHECK(seen[0].path == "/v1/notifications");
    CHECK(seen[0].body ==
          R"([{"notification_id":7,"status":"DISMISSED","updated_at":99},{"notification_id":3,"status":"OPEN"}])");
}

TEST_CASE("dismiss_matching posts the filter and returns how many were dismissed") {
    FakeApi api;
    api.server().Post("/v1/notifications/dismiss", [](const httplib::Request&, httplib::Response& res) {
        reply_json(res, 200, R"({"dismissed": 7})");
    });
    api.start();
    const auto client = client_for(api.socket_path());

    const auto result = client.dismiss_matching(ncc::NotificationFilter{
        {ncc::NotificationStatus::kOpen, ncc::NotificationStatus::kExpired}, 100, 200, 300, "a/b c"});
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == 7);
    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].method == "POST");
    CHECK(seen[0].params.find("status")->second == "open,expired");
    CHECK(seen[0].params.find("created_at_gte")->second == "100");
    CHECK(seen[0].params.find("created_at_lt")->second == "200");
    CHECK(seen[0].params.find("updated_at_lt")->second == "300");
    CHECK(seen[0].params.find("app_name")->second == "a/b c");

    // No statuses and no bounds: no parameters (the server's default is all unread).
    REQUIRE(client.dismiss_matching(ncc::NotificationFilter{{}, std::nullopt, std::nullopt, std::nullopt, std::nullopt})
                .is_ok());
    CHECK(api.seen().at(1).params.empty());
}

TEST_CASE("delete_by_status sends the statuses and returns the count") {
    FakeApi api;
    std::string reply = R"({"deleted": 5})";
    api.server().Delete("/v1/notifications",
                        [&reply](const httplib::Request&, httplib::Response& res) { reply_json(res, 200, reply); });
    api.start();
    const auto client = client_for(api.socket_path());

    const auto result = client.delete_by_status(
        {ncc::NotificationStatus::kDismissed, ncc::NotificationStatus::kClosedUndefined}, std::nullopt);
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == 5);
    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].method == "DELETE");
    CHECK(seen[0].params.find("status")->second == "dismissed,closed_undefined");
    CHECK(seen[0].params.count("app_name") == 0);
    REQUIRE(client.delete_by_status({ncc::NotificationStatus::kDismissed}, std::string("Telegram Desktop")).is_ok());
    CHECK(api.seen().at(1).params.find("app_name")->second == "Telegram Desktop");

    reply = R"({"deleted": -1})";  // Not a count.
    const auto bad = client.delete_by_status({ncc::NotificationStatus::kDismissed}, std::nullopt);
    REQUIRE_FALSE(bad.is_ok());
    CHECK(bad.get_error().kind == ncc::ErrorKind::kProtocol);
}

TEST_CASE("list_app_notifications puts the app's name in the path, encoded") {
    FakeApi api;
    std::string raw_target;  // As sent, before the server decodes it.
    api.server().set_pre_routing_handler([&raw_target](const httplib::Request& req, httplib::Response&) {
        raw_target = req.target;
        return httplib::Server::HandlerResponse::Unhandled;
    });
    api.server().Get(R"(/v1/notifications/(.+))",
                     [](const httplib::Request&, httplib::Response& res) { reply_page(res, kTwoNotifications, "61"); });
    api.start();

    const ncc::NotificationFilter filter{
        {ncc::NotificationStatus::kOpen}, std::nullopt, std::nullopt, std::nullopt, "ignored: the path names the app"};
    const auto result = client_for(api.socket_path()).list_app_notifications("Telegram Desktop/β", filter, 50, 50);
    REQUIRE(result.is_ok());
    CHECK(result.get_ok().total == 61);
    CHECK(result.get_ok().notifications.size() == 2);

    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].path == "/v1/notifications/Telegram Desktop/β");  // Decoded by the server.
    CHECK_THAT(raw_target, ContainsSubstring("/v1/notifications/Telegram%20Desktop%2F%CE%B2?"));
    CHECK(seen[0].params.find("status")->second == "open");
    CHECK(seen[0].params.find("offset")->second == "50");
    CHECK(seen[0].params.count("app_name") == 0);
}

TEST_CASE("list_app_notifications of an app without a name uses the query parameter") {
    FakeApi api;
    api.server().Get("/v1/notifications",
                     [](const httplib::Request&, httplib::Response& res) { reply_page(res, kTwoNotifications, "2"); });
    api.start();

    REQUIRE(client_for(api.socket_path()).list_app_notifications("", {}, 0, 50).is_ok());

    const auto seen = api.seen();
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].path == "/v1/notifications");
    REQUIRE(seen[0].params.count("app_name") == 1);  // Without it: every app's.
    CHECK(seen[0].params.find("app_name")->second.empty());
}

TEST_CASE("list_apps reads every app with its icon and counts") {
    FakeApi api;
    std::string reply = R"([
        {"app_name": "Mail", "app_icon": "mail-unread", "desktop_entry": "org.kde.kmail2", "first_seen_at": 10,
         "last_seen_at": 20, "total": 5, "open": 2, "expired": 1},
        {"app_name": "bare", "total": 0, "open": 0, "expired": 0}
    ])";
    api.server().Get("/v1/apps",
                     [&reply](const httplib::Request&, httplib::Response& res) { reply_json(res, 200, reply); });
    api.start();
    const auto client = client_for(api.socket_path());

    const auto result = client.list_apps();
    REQUIRE(result.is_ok());
    REQUIRE(result.get_ok().size() == 2);
    CHECK(result.get_ok()[0] == ncc::App{"Mail", "mail-unread", "org.kde.kmail2", 10, 20, 5, 2, 1});
    CHECK(result.get_ok()[1] == ncc::App{"bare", "", "", 0, 0, 0, 0, 0});  // Optional fields default.

    for (const std::string bad :
         {R"({"app_name": "x"})", R"([{"app_name": "x"}])", R"([{"total": 1, "open": 0, "expired": 0}])"}) {
        INFO(bad);
        reply = bad;
        const auto malformed = client.list_apps();
        REQUIRE_FALSE(malformed.is_ok());
        CHECK(malformed.get_error().kind == ncc::ErrorKind::kProtocol);
    }
}

TEST_CASE("Server errors carry the HTTP status and the server's message") {
    FakeApi api;
    api.server().Get("/v1/notifications", [](const httplib::Request&, httplib::Response& res) {
        reply_json(res, 400, R"({"error":"'limit' must be at most 1000"})");
    });
    api.server().Get("/v1/ping", [](const httplib::Request&, httplib::Response& res) {
        res.status = 500;
        res.set_content("boom", "text/plain");  // Not the API's error format.
    });
    api.start();
    const auto client = client_for(api.socket_path());

    const auto list = client.list_notifications(
        ncc::NotificationFilter{
            {ncc::NotificationStatus::kOpen}, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
        0, 5000);
    REQUIRE_FALSE(list.is_ok());
    CHECK(list.get_error() == ncc::Error{ncc::ErrorKind::kServer, 400, "'limit' must be at most 1000"});

    const auto ping = client.ping();
    REQUIRE_FALSE(ping.is_ok());
    CHECK(ping.get_error() == ncc::Error{ncc::ErrorKind::kServer, 500, "HTTP 500 Internal Server Error"});

    const auto dismiss = client.dismiss(1, std::nullopt);  // No such route on the fake server.
    REQUIRE_FALSE(dismiss.is_ok());
    CHECK(dismiss.get_error().kind == ncc::ErrorKind::kServer);
    CHECK(dismiss.get_error().http_status == 404);
}

TEST_CASE("Responses that break the API contract are protocol errors") {
    FakeApi api;
    std::string body;
    api.server().Get("/v1/notifications",
                     [&body](const httplib::Request&, httplib::Response& res) { reply_page(res, body, "1"); });
    api.server().Get("/v1/ping",
                     [&body](const httplib::Request&, httplib::Response& res) { reply_json(res, 200, body); });
    api.start();
    const auto client = client_for(api.socket_path());

    const auto list_error = [&](const std::string& reply) {
        body = reply;
        const auto result = client.list_notifications(
            ncc::NotificationFilter{
                {ncc::NotificationStatus::kOpen}, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
            0, 50);
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kProtocol);
        return result.get_error().message;
    };

    CHECK_THAT(list_error("not json"), ContainsSubstring("invalid JSON"));
    CHECK_THAT(list_error(R"({"id": 1})"), ContainsSubstring("array"));
    CHECK_THAT(list_error(R"([{"id": 1}])"), ContainsSubstring("malformed notification"));
    CHECK_THAT(list_error(R"([{"id": "1", "dbus_id": 1, "app_name": "a", "summary": "s", "body": "b",
                               "created_at": 1, "status": "OPEN"}])"),
               ContainsSubstring("malformed notification"));
    CHECK_THAT(list_error(R"([{"id": 1, "dbus_id": 1, "app_name": "a", "summary": "s", "body": "b",
                               "created_at": 1, "status": "ARCHIVED"}])"),
               ContainsSubstring("unknown status"));
    CHECK_THAT(list_error(R"([{"id": 1, "dbus_id": 4294967296, "app_name": "a", "summary": "s", "body": "b",
                               "created_at": 1, "status": "OPEN"}])"),
               ContainsSubstring("out of range"));

    body = R"({"status": "ok"})";  // No version.
    const auto ping = client.ping();
    REQUIRE_FALSE(ping.is_ok());
    CHECK(ping.get_error().kind == ncc::ErrorKind::kProtocol);
}

TEST_CASE("A missing server is a connection error that says what to check") {
    TempDir dir;

    SECTION("no socket file") {
        const auto result = client_for(dir.file("missing.sock")).ping();
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kConnection);
        CHECK(result.get_error().http_status == 0);
        CHECK_THAT(result.get_error().message, ContainsSubstring("is notification-centerd running?"));
    }

    SECTION("a socket file nobody listens on (left by a crashed server)") {
        const auto path = dir.file("stale.sock");
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
        REQUIRE(::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0);
        ::close(fd);

        const auto result = client_for(path).list_notifications(
            ncc::NotificationFilter{
                {ncc::NotificationStatus::kOpen}, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
            0, 1);
        REQUIRE_FALSE(result.is_ok());
        CHECK(result.get_error().kind == ncc::ErrorKind::kConnection);
        CHECK_THAT(result.get_error().message, ContainsSubstring("cannot talk to the server"));
    }
}

TEST_CASE("A server slower than the read timeout is a connection error") {
    FakeApi api;
    api.server().Get("/v1/ping", [](const httplib::Request&, httplib::Response& res) {
        std::this_thread::sleep_for(600ms);
        reply_json(res, 200, R"({"status":"ok","version":"1"})");
    });
    api.start();

    const ncc::NotificationCenterClient impatient(api.socket_path(), 500ms, 100ms);
    const auto started = std::chrono::steady_clock::now();
    const auto result = impatient.ping();
    REQUIRE_FALSE(result.is_ok());
    CHECK(result.get_error().kind == ncc::ErrorKind::kConnection);
    CHECK(std::chrono::steady_clock::now() - started < 500ms);
}

TEST_CASE("One client can be used from several threads at once") {
    FakeApi api;
    api.server().Get("/v1/ping", [](const httplib::Request&, httplib::Response& res) {
        std::this_thread::sleep_for(20ms);
        reply_json(res, 200, R"({"status":"ok","version":"1"})");
    });
    api.start();

    const auto client = client_for(api.socket_path());
    std::atomic<int> ok = 0;
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&] {
            for (int j = 0; j < 5; ++j) {
                if (client.ping().is_ok()) {
                    ++ok;
                }
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    CHECK(ok == 40);
    CHECK(client.endpoint() == api.socket_path());
}
