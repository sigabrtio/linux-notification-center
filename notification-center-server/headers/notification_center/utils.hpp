#pragma once

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <istream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <httplib.h>
#include <sqlite3.h>
#include <systemd/sd-bus.h>
#include <nlohmann/json.hpp>

#include "notification_center/listener.hpp"
#include "notification_center/monitor_config.hpp"
#include "notification_center/notification.hpp"
#include "notification_center/sqlite_wrapper.hpp"

// Helper functions shared by, or internal to, the library and the daemon.

namespace nc::utils {
    constexpr int kMaxHintDepth = 16;
    constexpr std::size_t kMaxPendingCalls = 1024;

    void check(int r, const char* what);

    // DBUS_SESSION_BUS_ADDRESS, else $XDG_RUNTIME_DIR/bus. Throws std::runtime_error if neither is set.
    std::string session_bus_address();
    std::string get_bus_id(sd_bus* bus);
    void read_or_throw(int r);
    nlohmann::json read_value(sd_bus_message* message, int depth);
    bool read_hints(sd_bus_message* message, nlohmann::json& hints);
    std::int64_t now_epoch_seconds();
    std::string_view close_reason(std::uint32_t reason);
    std::string portal_icon(const nlohmann::json& content);
    std::string string_member(const nlohmann::json& object, const char* key);

    // --- D-Bus connections ---

    std::unique_ptr<sd_bus, BusUnref> new_sd_bus();
    void register_as_monitor(sd_bus* bus, const std::vector<std::string>& rules);

    // --- SQLite statements ---

    int bind_value(sqlite3_stmt* stmt, int index, const nc::SqliteValue& value);

    // Steps a statement to completion, discarding any rows (e.g. from INSERT ... RETURNING).
    bool run_to_completion(sqlite3_stmt* stmt);

    // --- Notification storage ---

    std::string_view error_name(nc::SqliteError error);

    // Returns the ok value, or throws with the operation name and the wrapper's error.
    template <typename T>
    T value_or_throw(cgrapht::Result<T, nc::SqliteError>&& result, std::string_view operation) {
        if (!result.is_ok()) {
            throw std::runtime_error(std::string(operation) +
                                     " failed: " + std::string(error_name(result.get_error())));
        }
        return std::move(result).consume_ok();
    }

    // SQLite integers are signed 64-bit; clamp unsigned paging values into range.
    std::int64_t clamp_to_int64(std::uint64_t value);
    std::string column_text(sqlite3_stmt* stmt, int column);
    std::string status_text(nc::NotificationStatus status);
    nc::NotificationStatus status_column(sqlite3_stmt* stmt, int column);

    // "?3, ?4, ?5" for count placeholders starting at ?first, with the statuses appended to params.
    std::string status_placeholders(const std::vector<nc::NotificationStatus>& statuses, std::size_t first,
                                    nc::SqliteParams& params);

    // The WHERE condition for a filter; appends its parameters to params (numbered after those
    // already there).
    std::string filter_condition(const nc::NotificationFilter& filter, nc::SqliteParams& params);
    void add_history(nc::SqliteWrapper& db, std::int64_t notification_id, nc::NotificationStatus status,
                     std::int64_t changed_at);

    // Inside a transaction: sets the unread notifications matching condition (with params) to
    // DISMISSED, with history, and reports which were OPEN.
    nc::Dismissal dismiss_where(nc::SqliteWrapper& db, const std::string& condition, const nc::SqliteParams& params);

    // Inside a transaction: adds the notification's app to the apps table, or updates its entry.
    // An empty icon or desktop entry keeps the one stored (not every notification sends them).
    void upsert_app(nc::SqliteWrapper& db, const nc::Notification& notification);

    // Commits, or throws if the transaction itself (BEGIN/COMMIT) failed.
    void commit_or_throw(cgrapht::Result<bool, nc::SqliteError>&& result, std::string_view operation);

    // Reads a row selected with notification.cpp's kNotificationColumns.
    nc::Notification notification_from_row(sqlite3_stmt* stmt);
    std::string actions_json(const nc::Notification& notification);

    // Hints must be a JSON object; anything else is stored as {}.
    std::string hints_json(const nc::Notification& notification);

    // Inside a transaction: adds the notification as OPEN, with history, and its app. Returns its id.
    std::int64_t insert_notification(nc::SqliteWrapper& db, const nc::Notification& notification,
                                     const std::string& server_name, std::uint32_t dbus_id);

    // FNV-1a, folded to 32 bits, of what makes two portal notifications the same one. Written out
    // because stored ids must not change with the standard library, as std::hash may.
    std::uint32_t content_id(const nc::Notification& notification);

    // --- HTTP API ---

    nlohmann::json to_json(const nc::Notification& n);

    // "open, dismissed, expired, closed_by_app, closed_undefined", for error messages.
    std::string status_names();
    void send_json(httplib::Response& res, int status, const nlohmann::json& body);
    void send_error(httplib::Response& res, int status, const std::string& message);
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
    std::optional<nc::NotificationStatus> parse_status(std::string text);

    // Reads the statuses of ?status=open,expired (repeating the parameter works too). Without the
    // parameter, all statuses. Returns false (after sending 400) if one is unknown.
    bool read_statuses_param(const httplib::Request& req, httplib::Response& res,
                             std::vector<nc::NotificationStatus>& statuses);

    // Reads an optional unsigned query parameter. Returns false (after sending 400) if it is malformed.
    bool read_u64_param(const httplib::Request& req, httplib::Response& res, const char* name, std::uint64_t& value);

    // Reads an optional signed query parameter. Returns false (after sending 400) if it is malformed.
    bool read_optional_i64_param(const httplib::Request& req, httplib::Response& res, const char* name,
                                 std::optional<std::int64_t>& value);

    // Reads the filter parameters several routes share: ?status=..&created_at_gte=..&created_at_lt=..
    // &updated_at_lt=..&app_name=.. (statuses as read_statuses_param reads them). Returns false
    // (after sending 400) if one is malformed.
    bool read_filter_params(const httplib::Request& req, httplib::Response& res, nc::NotificationFilter& filter);
    nlohmann::json to_json(const nc::AppSummary& app);

    // Makes socket_path free to bind: removes a socket file left behind by a process that is gone,
    // but refuses to touch a socket another instance is still serving, or a file that is not a socket.
    void claim_socket_path(const std::string& socket_path);

    // --- Desktop files ---

    // Where desktop files are looked for, most important first (XDG Base Directory spec).
    std::vector<std::filesystem::path> data_dirs();
    std::string_view trimmed(std::string_view text);

    // "Name" in the [Desktop Entry] group; empty if absent.
    std::string read_name(std::istream& file);

    // --- Instance lock ---

    // The pid written in the lock file; nullopt if there is none.
    std::optional<pid_t> recorded_holder(int fd);

    // --- Command line and startup ---

    struct Options {
        std::string db_path;
        std::string socket_path;
        std::string config_path;  // Empty: the default one, if it exists.
        bool replace = false;     // Stop the daemon that uses the database, if any, and take over.
    };

    constexpr std::string_view kUsage =
        "Usage: notification-centerd [--db PATH] [--socket PATH] [--config PATH] [--replace]\n"
        "\n"
        "  --db PATH      SQLite database (default: $XDG_STATE_HOME/notification-center/notifications.db,\n"
        "                 or ~/.local/state/notification-center/notifications.db)\n"
        "  --socket PATH  Unix socket for the API (default: $XDG_RUNTIME_DIR/notification-center.sock)\n"
        "  --config PATH  Which sources to record (default: $XDG_CONFIG_HOME/notification-center/config.json,\n"
        "                 or ~/.config/notification-center/config.json, if it exists)\n"
        "  --replace      Stop the notification-centerd that uses the database, if any, and take over\n"
        "  --version      Print the version and exit\n"
        "  --help         Print this help and exit\n";

    std::string default_db_path();

    // Returns false if the program should exit successfully right away (--help, --version).
    bool parse_args(int argc, char** argv, Options& options);

    // A file named with --config must exist; the default one need not.
    nc::MonitorConfig load_config(const std::string& config_path);

    // The database directory holds private data: create it readable by the user only.
    void ensure_parent_directory(const std::string& file_path);

    // Makes the file readable and writable by the user only (0600), creating it if needed. SQLite gives
    // the -wal and -shm files it puts next to a database the database's mode.
    void ensure_private_file(const std::string& path);
}  // namespace nc::utils
