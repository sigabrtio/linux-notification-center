#include "notification_center/utils.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <sstream>
#include <type_traits>

#include <glog/logging.h>

#include "notification_center/server.hpp"
#include "notification_center/version.hpp"

namespace {
    struct MalformedValue : std::exception {};
}

namespace nc::utils {
    void check(const int r, const char* what) {
        if (r < 0) {
            throw std::runtime_error(std::string(what) + " failed: " + std::strerror(-r));
        }
    }

    std::string session_bus_address() {
        if (const char* address = std::getenv("DBUS_SESSION_BUS_ADDRESS"); address != nullptr && *address != '\0') {
            return address;
        }
        if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR"); runtime_dir != nullptr && *runtime_dir != '\0') {
            return std::string("unix:path=") + runtime_dir + "/bus";
        }
        throw std::runtime_error("no session bus: neither DBUS_SESSION_BUS_ADDRESS nor XDG_RUNTIME_DIR is set");
    }

    std::string get_bus_id(sd_bus* bus) {
        sd_bus_message* raw_reply = nullptr;
        sd_bus_error error = SD_BUS_ERROR_NULL;
        const int r = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                         "GetId", &error, &raw_reply, "");
        sd_bus_error_free(&error);
        check(r, "GetId");
        const std::unique_ptr<sd_bus_message, MessageUnref> reply(raw_reply);
        const char* id = nullptr;
        check(sd_bus_message_read(reply.get(), "s", &id), "reading GetId's reply");
        return id;
    }

    void read_or_throw(int r) {
        if (r < 0) {
            throw MalformedValue{};
        }
    }

    nlohmann::json read_value(sd_bus_message* message, int depth) {
        char type = 0;
        const char* contents = nullptr;
        if (depth > kMaxHintDepth || sd_bus_message_peek_type(message, &type, &contents) <= 0) {
            throw MalformedValue{};
        }
        switch (type) {
            case 'y': {
                std::uint8_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'b': {
                int v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v != 0;
            }
            case 'n': {
                std::int16_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'q': {
                std::uint16_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'i': {
                std::int32_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'u': {
                std::uint32_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'x': {
                std::int64_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 't': {
                std::uint64_t v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'd': {
                double v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v;
            }
            case 'h': {
                int v = 0;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return "fd";
            }
            case 's':
            case 'o':
            case 'g': {
                const char* v = nullptr;
                read_or_throw(sd_bus_message_read_basic(message, type, &v));
                return v != nullptr ? v : "";
            }
            case 'v': {
                read_or_throw(sd_bus_message_enter_container(message, 'v', contents));
                nlohmann::json value = read_value(message, depth + 1);
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            case 'a': {
                if (std::string_view(contents) == "y") {
                    const void* bytes = nullptr;
                    std::size_t size = 0;
                    read_or_throw(sd_bus_message_read_array(message, 'y', &bytes, &size));
                    return {{"bytes", size}};
                }
                const bool is_dict = contents[0] == '{';
                read_or_throw(sd_bus_message_enter_container(message, 'a', contents));
                nlohmann::json value = is_dict ? nlohmann::json::object() : nlohmann::json::array();
                if (is_dict) {
                    // Entry contents: the array's element type without its braces, e.g. "sv".
                    const std::string entry(contents + 1, std::strlen(contents) - 2);
                    while (sd_bus_message_enter_container(message, 'e', entry.c_str()) > 0) {
                        const nlohmann::json key = read_value(message, depth + 1);
                        value[key.is_string() ? key.get<std::string>() : key.dump()] = read_value(message, depth + 1);
                        read_or_throw(sd_bus_message_exit_container(message));
                    }
                } else {
                    while (sd_bus_message_at_end(message, 0) == 0) {
                        value.push_back(read_value(message, depth + 1));
                    }
                }
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            case 'r': {
                read_or_throw(sd_bus_message_enter_container(message, 'r', contents));
                nlohmann::json value = nlohmann::json::array();
                while (sd_bus_message_at_end(message, 0) == 0) {
                    value.push_back(read_value(message, depth + 1));
                }
                read_or_throw(sd_bus_message_exit_container(message));
                return value;
            }
            default:
                throw MalformedValue{};
        }
    }

    bool read_hints(sd_bus_message* message, nlohmann::json& hints) {
        hints = nlohmann::json::object();
        if (sd_bus_message_enter_container(message, 'a', "{sv}") <= 0) {
            return false;
        }
        try {
            while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
                const char* key = nullptr;
                read_or_throw(sd_bus_message_read(message, "s", &key));
                hints[key] = read_value(message, 0);
                read_or_throw(sd_bus_message_exit_container(message));
            }
            return sd_bus_message_exit_container(message) >= 0;
        } catch (const MalformedValue&) {
            return false;
        }
    }

    std::int64_t now_epoch_seconds() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    std::string_view close_reason(std::uint32_t reason) {
        switch (reason) {
            case 1:
                return "expired";
            case 2:
                return "dismissed by the user";
            case 3:
                return "closed by CloseNotification";
            default:
                return "undefined";
        }
    }

    std::string portal_icon(const nlohmann::json& content) {
        const auto icon = content.find("icon");
        if (icon == content.end() || !icon->is_array() || icon->size() != 2 || (*icon)[0] != "themed" ||
            !(*icon)[1].is_array() || (*icon)[1].empty() || !(*icon)[1][0].is_string()) {
            return "";
        }
        return (*icon)[1][0].get<std::string>();
    }

    std::string string_member(const nlohmann::json& object, const char* key) {
        const auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    // --- D-Bus connections ---

    std::unique_ptr<sd_bus, BusUnref> new_sd_bus() {
        sd_bus* raw = nullptr;
        check(sd_bus_new(&raw), "sd_bus_new");
        std::unique_ptr<sd_bus, BusUnref> bus(raw);  // Owned from here on: a failed check releases it.
        check(sd_bus_set_monitor(bus.get(), 1), "sd_bus_set_monitor");
        check(sd_bus_set_address(bus.get(), session_bus_address().c_str()), "sd_bus_set_address");
        check(sd_bus_set_bus_client(bus.get(), 1), "sd_bus_set_bus_client");
        check(sd_bus_start(bus.get()), "connecting to the session bus");
        return bus;
    }

    void register_as_monitor(sd_bus* bus, const std::vector<std::string>& rules) {
        // opts points into rules, which the caller keeps alive during this call.
        std::vector<char*> opts;
        for (const std::string& rule : rules) {
            opts.push_back(const_cast<char*>(rule.c_str()));
        }
        opts.push_back(nullptr);

        // Now register as monitor
        sd_bus_message* raw = nullptr;
        check(sd_bus_message_new_method_call(bus, &raw, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                             "org.freedesktop.DBus.Monitoring", "BecomeMonitor"),
              "creating BecomeMonitor call");

        std::unique_ptr<sd_bus_message, MessageUnref> call{raw};
        check(sd_bus_message_append_strv(call.get(), opts.data()), "appending match rules");
        check(sd_bus_message_append(call.get(), "u", 0u), "appending flags");

        sd_bus_error error = SD_BUS_ERROR_NULL;
        check(sd_bus_call(bus, call.get(), 0, &error, nullptr), "Become Monitor");
    }

    // --- SQLite statements ---

    int bind_value(sqlite3_stmt* stmt, int index, const nc::SqliteValue& value) {
        return std::visit(
            [&](const auto& v) -> int {
                using V = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<V, std::nullptr_t>) {
                    return sqlite3_bind_null(stmt, index);
                } else if constexpr (std::is_same_v<V, std::int64_t>) {
                    return sqlite3_bind_int64(stmt, index, v);
                } else if constexpr (std::is_same_v<V, double>) {
                    return sqlite3_bind_double(stmt, index, v);
                } else {
                    static_assert(std::is_same_v<V, std::string>);
                    return sqlite3_bind_text64(stmt, index, v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
                }
            },
            value);
    }

    bool run_to_completion(sqlite3_stmt* stmt) {
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        }
        return rc == SQLITE_DONE;
    }

    // --- Notification storage ---

    std::string_view error_name(nc::SqliteError error) {
        switch (error) {
            case nc::SqliteError::CONNECTION_ERROR:
                return "CONNECTION_ERROR";
            case nc::SqliteError::INVALID_ARGUMENT:
                return "INVALID_ARGUMENT";
            case nc::SqliteError::UNKNOWN_ERROR:
                return "UNKNOWN_ERROR";
        }
        return "?";
    }

    std::int64_t clamp_to_int64(std::uint64_t value) {
        return static_cast<std::int64_t>(std::min<std::uint64_t>(value, std::numeric_limits<std::int64_t>::max()));
    }

    std::string column_text(sqlite3_stmt* stmt, int column) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, column));
        return text ? std::string(text, sqlite3_column_bytes(stmt, column)) : std::string();
    }

    std::string status_text(nc::NotificationStatus status) {
        return std::string(nc::to_string(status));
    }

    nc::NotificationStatus status_column(sqlite3_stmt* stmt, int column) {
        // The CHECK constraint keeps other values out.
        return nc::status_from_string(column_text(stmt, column)).value_or(nc::NotificationStatus::kOpen);
    }

    std::string status_placeholders(const std::vector<nc::NotificationStatus>& statuses, std::size_t first,
                                    nc::SqliteParams& params) {
        std::string placeholders;
        for (std::size_t i = 0; i < statuses.size(); ++i) {
            placeholders += (i == 0 ? "?" : ", ?") + std::to_string(first + i);
            params.emplace_back(status_text(statuses[i]));
        }
        return placeholders;
    }

    std::string filter_condition(const nc::NotificationFilter& filter, nc::SqliteParams& params) {
        std::string condition = "status IN (" + status_placeholders(filter.statuses, params.size() + 1, params) + ")";
        if (filter.created_at_gte) {
            params.emplace_back(*filter.created_at_gte);
            condition += " AND created_at >= ?" + std::to_string(params.size());
        }
        if (filter.created_at_lt) {
            params.emplace_back(*filter.created_at_lt);
            condition += " AND created_at < ?" + std::to_string(params.size());
        }
        if (filter.updated_at_lt) {
            params.emplace_back(*filter.updated_at_lt);
            condition += " AND updated_at < ?" + std::to_string(params.size());
        }
        if (filter.app_name) {
            params.emplace_back(*filter.app_name);
            condition += " AND app_name = ?" + std::to_string(params.size());
        }
        return condition;
    }

    void add_history(nc::SqliteWrapper& db, std::int64_t notification_id, nc::NotificationStatus status,
                     std::int64_t changed_at) {
        value_or_throw(db.update("INSERT INTO status_history (notification_id, status, changed_at) VALUES (?1, ?2, ?3)",
                                 {notification_id, status_text(status), changed_at}),
                       "adding status history");
    }

    nc::Dismissal dismiss_where(nc::SqliteWrapper& db, const std::string& condition, const nc::SqliteParams& params) {
        struct Row {
            std::int64_t id = 0;
            nc::NotificationStatus status = nc::NotificationStatus::kOpen;
            nc::ShownNotification shown;
        };
        // Unread only: dismissing never rewrites how a handled notification ended.
        const std::string unread = "(" + condition + ") AND status IN ('" + status_text(nc::NotificationStatus::kOpen) +
                                   "', '" + status_text(nc::NotificationStatus::kExpired) + "')";
        // The SELECT and the UPDATE see the same rows: the transaction holds the write lock.
        const auto rows = value_or_throw(
            db.query<Row>(
                "SELECT id, status, bus_id, server_name, dbus_id FROM notifications WHERE " + unread,
                [](nc::Statement& stmt) {
                    return Row{sqlite3_column_int64(stmt.get(), 0), status_column(stmt.get(), 1),
                               nc::ShownNotification{column_text(stmt.get(), 2), column_text(stmt.get(), 3),
                                                     static_cast<std::uint32_t>(sqlite3_column_int64(stmt.get(), 4))}};
                },
                params),
            "dismiss lookup");
        value_or_throw(db.update("UPDATE notifications SET status = '" +
                                     status_text(nc::NotificationStatus::kDismissed) + "' WHERE " + unread,
                                 params),
                       "dismiss");
        nc::Dismissal dismissal;
        const std::int64_t now = now_epoch_seconds();
        for (const Row& row : rows) {
            add_history(db, row.id, nc::NotificationStatus::kDismissed, now);
            if (row.status == nc::NotificationStatus::kOpen) {
                dismissal.were_open.push_back(row.shown);
            }
        }
        dismissal.dismissed = rows.size();
        return dismissal;
    }

    void upsert_app(nc::SqliteWrapper& db, const nc::Notification& notification) {
        value_or_throw(db.update(R"sql(
            INSERT INTO apps (app_name, app_icon, desktop_entry, first_seen_at, last_seen_at)
            VALUES (?1, ?2, ?3, ?4, ?4)
            ON CONFLICT (app_name) DO UPDATE SET
                app_icon      = CASE WHEN excluded.app_icon <> '' THEN excluded.app_icon ELSE apps.app_icon END,
                desktop_entry = CASE WHEN excluded.desktop_entry <> '' THEN excluded.desktop_entry
                                     ELSE apps.desktop_entry END,
                last_seen_at  = MAX(apps.last_seen_at, excluded.last_seen_at)
        )sql",
                                 {notification.app_name, notification.app_icon,
                                  nc::string_hint(notification, "desktop-entry"), notification.created_at}),
                       "recording the app");
    }

    void commit_or_throw(cgrapht::Result<bool, nc::SqliteError>&& result, std::string_view operation) {
        value_or_throw(std::move(result), operation);
    }

    nc::Notification notification_from_row(sqlite3_stmt* stmt) {
        nc::Notification n;
        n.id = sqlite3_column_int64(stmt, 0);
        n.bus_id = column_text(stmt, 1);
        n.sender_id = column_text(stmt, 2);
        n.serial = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 3));
        n.server_name = column_text(stmt, 4);
        n.dbus_id = static_cast<std::uint32_t>(sqlite3_column_int64(stmt, 5));
        n.app_name = column_text(stmt, 6);
        n.replaces_id = static_cast<std::uint32_t>(sqlite3_column_int64(stmt, 7));
        n.app_icon = column_text(stmt, 8);
        n.summary = column_text(stmt, 9);
        n.body = column_text(stmt, 10);
        const nlohmann::json actions = nlohmann::json::parse(column_text(stmt, 11), nullptr, false);
        if (actions.is_array()) {
            for (const auto& action : actions) {
                if (action.is_string()) {
                    n.actions.push_back(action.get<std::string>());
                }
            }
        }
        n.hints = column_text(stmt, 12);
        n.expire_timeout = static_cast<std::int32_t>(sqlite3_column_int64(stmt, 13));
        n.created_at = sqlite3_column_int64(stmt, 14);
        n.updated_at = sqlite3_column_int64(stmt, 15);
        n.status = status_column(stmt, 16);
        return n;
    }

    std::string actions_json(const nc::Notification& notification) {
        return nlohmann::json(notification.actions).dump();
    }

    std::string hints_json(const nc::Notification& notification) {
        const nlohmann::json hints = nlohmann::json::parse(notification.hints, nullptr, false);
        return hints.is_object() ? hints.dump() : std::string("{}");
    }

    std::int64_t insert_notification(nc::SqliteWrapper& db, const nc::Notification& notification,
                                     const std::string& server_name, std::uint32_t dbus_id) {
        // Its id is one more than the largest (inside the transaction, so no
        // other insert can take the same one).
        const auto ids = value_or_throw(
            db.query<std::int64_t>(
                R"sql(
            INSERT INTO notifications (id, bus_id, sender_id, serial, server_name, dbus_id, app_name, replaces_id,
                                       app_icon, summary, body, actions, hints, expire_timeout, created_at,
                                       updated_at, status)
            VALUES ((SELECT COALESCE(MAX(id), 0) + 1 FROM notifications), ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9,
                    ?10, ?11, ?12, ?13, ?14, ?14, 'OPEN')
            RETURNING id
        )sql",
                [](nc::Statement& stmt) { return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)); },
                {notification.bus_id, notification.sender_id, clamp_to_int64(notification.serial), server_name,
                 static_cast<std::int64_t>(dbus_id), notification.app_name,
                 static_cast<std::int64_t>(notification.replaces_id), notification.app_icon, notification.summary,
                 notification.body, actions_json(notification), hints_json(notification),
                 static_cast<std::int64_t>(notification.expire_timeout), notification.created_at}),
            "inserting the notification");
        if (ids.size() != 1) {
            throw std::runtime_error("inserting the notification returned no id");
        }
        add_history(db, ids.front(), nc::NotificationStatus::kOpen, notification.created_at);
        upsert_app(db, notification);
        return ids.front();
    }

    std::uint32_t content_id(const nc::Notification& notification) {
        std::uint64_t hash = 14695981039346656037u;
        for (const std::string* text : {&notification.app_name, &notification.summary, &notification.body}) {
            // c_str()'s terminator is included, so that "ab" + "c" and "a" + "bc" differ.
            for (std::size_t i = 0; i <= text->size(); ++i) {
                hash = (hash ^ static_cast<unsigned char>(text->c_str()[i])) * 1099511628211u;
            }
        }
        return static_cast<std::uint32_t>(hash ^ (hash >> 32));
    }

    // --- HTTP API ---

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

    std::optional<nc::NotificationStatus> parse_status(std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::toupper(c); });
        return nc::status_from_string(text);
    }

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

    // --- Desktop files ---

    std::vector<std::filesystem::path> data_dirs() {
        std::vector<std::filesystem::path> dirs;
        const char* data_home = std::getenv("XDG_DATA_HOME");
        const char* home = std::getenv("HOME");
        if (data_home != nullptr && *data_home != '\0') {
            dirs.emplace_back(data_home);
        } else if (home != nullptr && *home != '\0') {
            dirs.push_back(std::filesystem::path(home) / ".local" / "share");
        }
        const char* listed = std::getenv("XDG_DATA_DIRS");
        std::istringstream list(listed != nullptr && *listed != '\0' ? listed : "/usr/local/share:/usr/share");
        for (std::string dir; std::getline(list, dir, ':');) {
            if (!dir.empty()) {
                dirs.emplace_back(dir);
            }
        }
        return dirs;
    }

    std::string_view trimmed(std::string_view text) {
        const std::size_t first = text.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) {
            return {};
        }
        return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
    }

    std::string read_name(std::istream& file) {
        bool in_entry = false;
        for (std::string line; std::getline(file, line);) {
            const std::string_view text = trimmed(line);
            if (text.starts_with('[')) {
                in_entry = text == "[Desktop Entry]";
                continue;
            }
            const std::size_t equals = text.find('=');
            if (in_entry && equals != std::string_view::npos && trimmed(text.substr(0, equals)) == "Name") {
                return std::string(trimmed(text.substr(equals + 1)));
            }
        }
        return "";
    }

    // --- Instance lock ---

    std::optional<pid_t> recorded_holder(int fd) {
        char buffer[32] = {};
        const ssize_t n = ::pread(fd, buffer, sizeof(buffer) - 1, 0);
        if (n <= 0) {
            return std::nullopt;
        }
        pid_t pid = 0;
        const auto [end, ec] = std::from_chars(buffer, buffer + n, pid);
        if (ec != std::errc() || end == buffer || pid <= 0) {
            return std::nullopt;
        }
        return pid;
    }

    // --- Command line and startup ---

    std::string default_db_path() {
        std::filesystem::path state_dir;
        if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && *xdg != '\0') {
            state_dir = xdg;
        } else if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
            state_dir = std::filesystem::path(home) / ".local" / "state";
        } else {
            throw std::runtime_error("neither XDG_STATE_HOME nor HOME is set; pass --db");
        }
        return (state_dir / "notification-center" / "notifications.db").string();
    }

    bool parse_args(int argc, char** argv, Options& options) {
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--help") {
                std::cout << kUsage;
                return false;
            }
            if (arg == "--version") {
                std::cout << "notification-centerd " << nc::version() << "\n";
                return false;
            }
            if ((arg == "--db" || arg == "--socket") && i + 1 < argc) {
                (arg == "--db" ? options.db_path : options.socket_path) = argv[++i];
                continue;
            }
            if (arg == "--config" && i + 1 < argc) {
                options.config_path = argv[++i];
                continue;
            }
            if (arg == "--replace") {
                options.replace = true;
                continue;
            }
            throw std::invalid_argument("unknown or incomplete argument: " + std::string(arg));
        }
        if (options.db_path.empty()) {
            options.db_path = default_db_path();
        }
        if (options.socket_path.empty()) {
            options.socket_path = nc::NotificationCenterServer::default_socket_path();
        }
        return true;
    }

    nc::MonitorConfig load_config(const std::string& config_path) {
        const std::string path = config_path.empty() ? nc::MonitorConfig::default_path() : config_path;
        if (config_path.empty() && (path.empty() || !std::filesystem::exists(path))) {
            LOG(INFO) << "No configuration file; using the built-in configuration";
            return nc::MonitorConfig();
        }
        LOG(INFO) << "Configuration: " << path;
        return nc::MonitorConfig::from_file(path);
    }

    void ensure_parent_directory(const std::string& file_path) {
        const auto dir = std::filesystem::path(file_path).parent_path();
        if (dir.empty() || std::filesystem::exists(dir)) {
            return;
        }
        std::filesystem::create_directories(dir);
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all, std::filesystem::perm_options::replace);
    }

    void ensure_private_file(const std::string& path) {
        const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (fd < 0) {
            throw std::runtime_error("cannot open " + path + ": " + std::strerror(errno));
        }
        const int r = ::fchmod(fd, 0600);  // One created earlier may have a wider mode.
        const int chmod_errno = errno;
        ::close(fd);
        if (r != 0) {
            throw std::runtime_error("cannot make " + path + " private: " + std::strerror(chmod_errno));
        }
    }
}  // namespace nc::utils
