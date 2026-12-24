#include "notification_center/notification.hpp"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <glog/logging.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "notification_center/version.hpp"

// File-local helpers (internal linkage).
namespace {

    constexpr std::uint64_t kMaxLimit = 1000;
    constexpr std::size_t kMaxStatusUpdates = 1000;
    // Fits kMaxStatusUpdates entries: one is at most ~62 bytes,
    // {"notification_id":9223372036854775807,"status":"DISMISSED"},
    constexpr std::size_t kMaxRequestBody = 128 * 1024;

    nlohmann::json to_json(const nc::Notification& n) {
        nlohmann::json history = nlohmann::json::array();
        for (const nc::StatusChange& change : n.status_history) {
            history.push_back({{"status", nc::to_string(change.status)}, {"changed_at", change.changed_at}});
        }
        const nlohmann::json hints = nlohmann::json::parse(n.hints, nullptr, false);
        return {
            {"id", n.id},
            {"bus_id", n.bus_id},
            {"sender_id", n.sender_id},
            {"serial", n.serial},
            {"server_name", n.server_name},
            {"dbus_id", n.dbus_id},
            {"app_name", n.app_name},
            {"replaces_id", n.replaces_id},
            {"app_icon", nc::effective_icon(n)},
            {"summary", n.summary},
            {"body", n.body},
            {"actions", n.actions},
            {"hints", hints.is_object() ? hints : nlohmann::json::object()},
            {"expire_timeout", n.expire_timeout},
            {"desktop_entry", nc::string_hint(n, "desktop-entry")},
            {"created_at", n.created_at},
            {"updated_at", n.updated_at},
            {"status", nc::to_string(n.status)},
            {"status_history", history},
        };
    }

    // "open, dismissed, expired, closed_by_app, closed_undefined", for error messages.
    std::string status_names() {
        std::string names;
        for (const nc::NotificationStatus status : nc::all_notification_statuses()) {
            std::string name(nc::to_string(status));
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            names += (names.empty() ? "" : ", ") + name;
        }
        return names;
    }

    void send_json(httplib::Response& res, int status, const nlohmann::json& body) {
        res.status = status;
        // Notification text comes from arbitrary apps and may not be valid UTF-8: replace, don't throw.
        res.set_content(body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace), "application/json");
    }

    void send_error(httplib::Response& res, int status, const std::string& message) {
        send_json(res, status, {{"error", message}});
    }

    template <typename Int>
    std::optional<Int> parse_int(std::string_view text) {
        Int value{};
        const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc() || end != text.data() + text.size() || text.empty()) {
            return std::nullopt;
        }
        return value;
    }

    // Query parameters are case-insensitive ("open", "OPEN").
    std::optional<nc::NotificationStatus> parse_status(std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::toupper(c); });
        return nc::status_from_string(text);
    }

    // Reads the statuses of ?status=open,expired (repeating the parameter works too). Without the
    // parameter, all statuses. Returns false (after sending 400) if one is unknown.
    bool read_statuses_param(const httplib::Request& req, httplib::Response& res,
                             std::vector<nc::NotificationStatus>& statuses) {
        statuses.clear();
        const std::size_t count = req.get_param_value_count("status");
        if (count == 0) {
            statuses = nc::all_notification_statuses();
            return true;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const std::string value = req.get_param_value("status", i);
            std::size_t start = 0;
            while (start <= value.size()) {
                const std::size_t comma = std::min(value.find(',', start), value.size());
                const auto status = parse_status(value.substr(start, comma - start));
                if (!status) {
                    send_error(res, 400, "'status' must be a comma-separated list of: " + status_names());
                    return false;
                }
                if (std::find(statuses.begin(), statuses.end(), *status) == statuses.end()) {
                    statuses.push_back(*status);
                }
                start = comma + 1;
            }
        }
        return true;
    }

    // Reads an optional unsigned query parameter. Returns false (after sending 400) if it is malformed.
    bool read_u64_param(const httplib::Request& req, httplib::Response& res, const char* name, std::uint64_t& value) {
        if (!req.has_param(name)) {
            return true;
        }
        const auto parsed = parse_int<std::uint64_t>(req.get_param_value(name));
        if (!parsed) {
            send_error(res, 400, std::string("'") + name + "' must be a non-negative integer");
            return false;
        }
        value = *parsed;
        return true;
    }

    // Reads an optional signed query parameter. Returns false (after sending 400) if it is malformed.
    bool read_optional_i64_param(const httplib::Request& req, httplib::Response& res, const char* name,
                                 std::optional<std::int64_t>& value) {
        value.reset();
        if (!req.has_param(name)) {
            return true;
        }
        const auto parsed = parse_int<std::int64_t>(req.get_param_value(name));
        if (!parsed) {
            send_error(res, 400, std::string("'") + name + "' must be an integer (Unix time in seconds)");
            return false;
        }
        value = *parsed;
        return true;
    }

    // Reads the filter parameters several routes share: ?status=..&created_at_gte=..&created_at_lt=..
    // &updated_at_lt=..&app_name=.. (statuses as read_statuses_param reads them). Returns false
    // (after sending 400) if one is malformed.
    bool read_filter_params(const httplib::Request& req, httplib::Response& res, nc::NotificationFilter& filter) {
        if (!read_statuses_param(req, res, filter.statuses) ||
            !read_optional_i64_param(req, res, "created_at_gte", filter.created_at_gte) ||
            !read_optional_i64_param(req, res, "created_at_lt", filter.created_at_lt) ||
            !read_optional_i64_param(req, res, "updated_at_lt", filter.updated_at_lt)) {
            return false;
        }
        filter.app_name.reset();
        if (req.has_param("app_name")) {
            filter.app_name = req.get_param_value("app_name");
        }
        return true;
    }

    nlohmann::json to_json(const nc::AppSummary& app) {
        return {
            {"app_name", app.app_name},
            {"app_icon", app.app_icon},
            {"desktop_entry", app.desktop_entry},
            {"first_seen_at", app.first_seen_at},
            {"last_seen_at", app.last_seen_at},
            {"total", app.total},
            {"open", app.open},
            {"expired", app.expired},
        };
    }

    // Makes socket_path free to bind: removes a socket file left behind by a process that is gone,
    // but refuses to touch a socket another instance is still serving, or a file that is not a socket.
    void claim_socket_path(const std::string& socket_path) {
        sockaddr_un addr{};
        if (socket_path.empty() || socket_path.size() >= sizeof(addr.sun_path)) {
            throw std::runtime_error("socket path must be 1-" + std::to_string(sizeof(addr.sun_path) - 1) +
                                     " bytes: " + socket_path);
        }

        struct stat st{};
        if (::lstat(socket_path.c_str(), &st) != 0) {
            if (errno == ENOENT) {
                return;
            }
            throw std::runtime_error("cannot inspect " + socket_path + ": " + std::strerror(errno));
        }
        if (!S_ISSOCK(st.st_mode)) {
            throw std::runtime_error(socket_path + " exists and is not a socket");
        }

        const int probe = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (probe < 0) {
            throw std::runtime_error(std::string("socket failed: ") + std::strerror(errno));
        }
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);
        const int connected = ::connect(probe, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
        const int connect_errno = errno;
        ::close(probe);

        if (connected == 0) {
            throw std::runtime_error("another instance is already serving " + socket_path);
        }
        if (connect_errno != ECONNREFUSED) {
            throw std::runtime_error("cannot check " + socket_path + ": " + std::strerror(connect_errno));
        }
        if (::unlink(socket_path.c_str()) != 0 && errno != ENOENT) {
            throw std::runtime_error("cannot remove stale socket " + socket_path + ": " + std::strerror(errno));
        }
    }

}  // namespace

nc::NotificationCenterServer::NotificationCenterServer(nc::SqliteWrapper& db, const std::string& socket_path,
                                                       const nc::MonitorConfig& config)
    : listener(db, config), repository(db), socket_path(socket_path) {}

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

    listener.open();
    try {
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
        listener.close();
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
    listener.close();
}
