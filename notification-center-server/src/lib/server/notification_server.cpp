#include "notification_center/notification.hpp"
#include "notification_center/server.hpp"

#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <vector>

#include <glog/logging.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "notification_center/utils.hpp"
#include "notification_center/version.hpp"

using namespace nc::utils;

// File-local constants (internal linkage).
namespace {

    constexpr std::uint64_t kMaxLimit = 1000;
    constexpr std::size_t kMaxStatusUpdates = 1000;
    // Fits kMaxStatusUpdates entries: one is at most ~62 bytes,
    // {"notification_id":9223372036854775807,"status":"DISMISSED"},
    constexpr std::size_t kMaxRequestBody = 128 * 1024;

}  // namespace

nc::NotificationCenterServer::NotificationCenterServer(nc::SqliteWrapper& db, const std::string& socket_path,
                                                       const nc::MonitorConfig& config)
    : repository(db), socket_path(socket_path) {
    if (config.notify_enabled) {
        listeners.emplace_back(std::make_unique<NotifyInterfaceListener>(repository));
    }
    if (config.portal_enabled) {
        listeners.emplace_back(std::make_unique<PortalListener>(repository));
    }
    LOG(INFO) << "Recording: notify " << (config.notify_enabled ? "on" : "off") << ", portal "
              << (config.portal_enabled ? "on" : "off");
    if (listeners.empty()) {
        LOG(WARNING) << "Both sources are disabled: no new notifications will be recorded";
    }
}

nc::NotificationCenterServer::~NotificationCenterServer() {
    stop();
}

std::string nc::NotificationCenterServer::default_socket_path() {
    const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR");
    if (runtime_dir == nullptr || *runtime_dir == '\0') {
        throw std::runtime_error("XDG_RUNTIME_DIR is not set; pass a socket path explicitly");
    }
    return std::string(runtime_dir) + "/notification-center.sock";
}

void nc::NotificationCenterServer::on_bus_lost(const std::function<void()>& handler) {
    for (const auto& l : listeners) {
        l->on_bus_lost(handler);
    }
}

void nc::NotificationCenterServer::start() {
    if (http) {
        throw std::logic_error("NotificationCenterServer is already started");
    }

    auto server = std::make_unique<httplib::Server>();
    server->set_address_family(AF_UNIX);
    server->set_payload_max_length(kMaxRequestBody);

    server->Get("/v1/ping", [](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, {{"status", "ok"}, {"version", nc::version()}});
    });

    // A page of notifications, newest first: GET /v1/notifications, and GET /v1/notifications/{app}
    // with app_name from the path (which wins over ?app_name=).
    const auto list = [this](const httplib::Request& req, httplib::Response& res,
                             const std::optional<std::string>& app_name) {
        nc::NotificationFilter filter;
        if (!read_filter_params(req, res, filter)) {
            return;
        }
        if (app_name) {
            filter.app_name = app_name;
        }
        std::uint64_t offset = 0;
        std::uint64_t limit = 50;
        if (!read_u64_param(req, res, "offset", offset) || !read_u64_param(req, res, "limit", limit)) {
            return;
        }
        if (limit > kMaxLimit) {
            send_error(res, 400, "'limit' must be at most " + std::to_string(kMaxLimit));
            return;
        }

        // Count and page in one read transaction, so the total matches the page.
        nlohmann::json body = nlohmann::json::array();
        std::uint64_t total = 0;
        repository.read_consistently([&] {
            total = repository.count_notifications(filter);
            for (const auto& notification : repository.list_notifications(filter, offset, limit)) {
                body.push_back(to_json(notification));
            }
        });
        // The body stays a plain array (older clients read it as is); the total, for paging, is
        // a header.
        res.set_header("X-Total-Count", std::to_string(total));
        send_json(res, 200, body);
    };
    server->Get("/v1/notifications",
                [list](const httplib::Request& req, httplib::Response& res) { list(req, res, std::nullopt); });
    // httplib matches the decoded path, so the app name arrives decoded ("Telegram%20Desktop" is
    // "Telegram Desktop"); (.+) also takes names with a slash in them.
    server->Get(R"(/v1/notifications/(.+))",
                [list](const httplib::Request& req, httplib::Response& res) { list(req, res, req.matches[1].str()); });

    // The apps that have sent notifications, alphabetical, with counts for each.
    server->Get("/v1/apps", [this](const httplib::Request&, httplib::Response& res) {
        nlohmann::json body = nlohmann::json::array();
        for (const nc::AppSummary& app : repository.list_apps()) {
            body.push_back(to_json(app));
        }
        send_json(res, 200, body);
    });

    server->Post(R"(/v1/notifications/(\d+)/dismiss)", [this](const httplib::Request& req, httplib::Response& res) {
        const auto id = parse_int<std::int64_t>(req.matches[1].str());
        if (!id) {
            send_error(res, 400, "invalid notification id");
            return;
        }
        // ?updated_at=T: what the client showed. If the app has replaced the notification since,
        // 409 and nothing changes, so new content is never dismissed unseen.
        std::optional<std::int64_t> updated_at;
        if (!read_optional_i64_param(req, res, "updated_at", updated_at)) {
            return;
        }
        // Committed first, then the popup closed: once the reply is sent the database is final, and
        // the server's NotificationClosed (reason 3) finds nothing OPEN to change.
        const auto dismissal = repository.dismiss(*id, updated_at);
        if (!dismissal) {
            send_error(res, 404, "no notification with id " + std::to_string(*id));
            return;
        }
        if (dismissal->conflict) {
            send_error(res, 409,
                       "notification " + std::to_string(*id) + " was replaced since updated_at " +
                           std::to_string(*updated_at) + "; nothing changed");
            return;
        }
        LOG(INFO) << "API: dismissed notification id " << *id << " (" << dismissal->dismissed << " changed)";
        closer.close_popups(dismissal->were_open);
        res.status = 204;
    });

    // Dismisses every unread notification matching ?status=open,expired&created_at_gte=..&created_at_lt=..
    // &updated_at_lt=..&app_name=.. (no status: both). Clients send created_at_lt just past the newest
    // notification they show, and updated_at_lt as of their last refresh, so one that arrived or
    // was replaced since is never dismissed unseen.
    server->Post("/v1/notifications/dismiss", [this](const httplib::Request& req, httplib::Response& res) {
        nc::NotificationFilter filter;
        if (!read_filter_params(req, res, filter)) {
            return;
        }
        if (req.get_param_value_count("status") == 0) {
            filter.statuses = {nc::NotificationStatus::kOpen, nc::NotificationStatus::kExpired};
        }
        for (const nc::NotificationStatus status : filter.statuses) {
            if (status != nc::NotificationStatus::kOpen && status != nc::NotificationStatus::kExpired) {
                send_error(res, 400,
                           "'status' may only include open and expired: only unread notifications can be dismissed");
                return;
            }
        }
        const nc::Dismissal dismissal = repository.dismiss_matching(filter);
        LOG(INFO) << "API: dismissed " << dismissal.dismissed << " notifications";
        closer.close_popups(dismissal.were_open);
        send_json(res, 200, {{"dismissed", dismissal.dismissed}});
    });

    // Batch status change: [{"notification_id": 1, "status": "DISMISSED"}, ...]. Clients list the
    // ids they show, so a notification that arrived since is never changed unseen. The whole batch
    // is checked before anything is written, and then written in one statement.
    server->Patch("/v1/notifications", [this](const httplib::Request& req, httplib::Response& res) {
        const nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
        if (!body.is_array()) {
            send_error(res, 400,
                       "body must be [{\"notification_id\": id, \"status\": \"DISMISSED\", \"updated_at\": T}, ...]"
                       " (updated_at optional)");
            return;
        }
        if (body.size() > kMaxStatusUpdates) {
            send_error(res, 400, "at most " + std::to_string(kMaxStatusUpdates) + " updates per request");
            return;
        }
        std::vector<nc::StatusUpdate> updates;
        for (const auto& entry : body) {
            if (!entry.is_object() || !entry.contains("notification_id") ||
                !entry["notification_id"].is_number_integer()) {
                send_error(res, 400, "each update needs an integer 'notification_id'");
                return;
            }
            const auto status = entry.contains("status") && entry["status"].is_string()
                                    ? parse_status(entry["status"].get<std::string>())
                                    : std::nullopt;
            if (!status) {
                send_error(res, 400, "each update needs a 'status', one of: " + status_names());
                return;
            }
            std::optional<std::int64_t> updated_at;
            if (entry.contains("updated_at")) {
                if (!entry["updated_at"].is_number_integer()) {
                    send_error(res, 400, "'updated_at' must be an integer (Unix time in seconds)");
                    return;
                }
                updated_at = entry["updated_at"].get<std::int64_t>();
            }
            updates.push_back(nc::StatusUpdate{entry["notification_id"].get<std::int64_t>(), *status, updated_at});
        }
        const nc::BatchUpdateResult result = repository.batch_update_status(updates);
        if (!result.conflicts.empty()) {
            // All or nothing: the client refreshes and decides again.
            send_json(res, 409,
                      {{"error", "some notifications were replaced since updated_at; nothing changed"},
                       {"conflicts", result.conflicts}});
            return;
        }
        LOG(INFO) << "API: batch status update of " << updates.size() << " entries changed " << result.updated;
        send_json(res, 200, {{"updated", result.updated}});
    });

    // Clearing history. The statuses must be named, and OPEN and EXPIRED (still unread: an expired
    // popup was never acted on) are refused, so no request deletes unread notifications or
    // everything by accident.
    server->Delete("/v1/notifications", [this](const httplib::Request& req, httplib::Response& res) {
        std::vector<nc::NotificationStatus> statuses;
        if (!req.has_param("status")) {
            send_error(res, 400, "'status' is required, e.g. ?status=dismissed,closed_by_app");
            return;
        }
        if (!read_statuses_param(req, res, statuses)) {
            return;
        }
        for (const nc::NotificationStatus status : statuses) {
            if (status == nc::NotificationStatus::kOpen || status == nc::NotificationStatus::kExpired) {
                send_error(res, 400, "unread notifications (open, expired) cannot be deleted");
                return;
            }
        }
        std::optional<std::string> app_name;
        if (req.has_param("app_name")) {
            app_name = req.get_param_value("app_name");  // Only this app's history.
        }
        const std::uint64_t deleted = repository.delete_by_status(statuses, app_name);
        LOG(INFO) << "API: deleted " << deleted << " notifications";
        send_json(res, 200, {{"deleted", deleted}});
    });

    // Unknown routes and wrong methods: give them a JSON body like every other error.
    server->set_error_handler([](const httplib::Request&, httplib::Response& res) {
        if (!res.body.empty()) {
            return httplib::Server::HandlerResponse::Unhandled;  // A handler already wrote an error body.
        }
        send_error(res, res.status, httplib::status_message(res.status));
        return httplib::Server::HandlerResponse::Handled;
    });

    server->set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
        std::string what = "unknown error";
        try {
            std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
        }
        LOG(ERROR) << req.method << " " << req.path << " failed: " << what;
        send_error(res, 500, "internal error");
    });

    try {
        for (const auto& l : listeners) {
            l->open();
        }
        closer.open();
        claim_socket_path(socket_path);
        // The port is ignored for AF_UNIX, but must not be 0: httplib reads 0 as "pick a free TCP port".
        if (!server->bind_to_port(socket_path, 80)) {
            throw std::runtime_error("cannot bind " + socket_path + ": " + std::strerror(errno));
        }
        // $XDG_RUNTIME_DIR is already private to the user; this also covers sockets placed elsewhere.
        ::chmod(socket_path.c_str(), 0600);
    } catch (...) {
        closer.close();
        for (const auto& l : listeners) {
            l->close();
        }
        throw;
    }

    http = std::move(server);
    http_thread = std::thread([server = http.get()] { server->listen_after_bind(); });
    http->wait_until_ready();
}

void nc::NotificationCenterServer::stop() {
    if (http) {
        http->stop();
        if (http_thread.joinable()) {
            http_thread.join();
        }
        http.reset();
        ::unlink(socket_path.c_str());  // Only reached if this instance bound it.
    }
    closer.close();
    for (const auto& l : listeners) {
        l->close();
    }
}
