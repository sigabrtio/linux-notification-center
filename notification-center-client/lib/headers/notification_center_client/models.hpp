#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cgrapht/models.hpp"

namespace ncc {

    // As the server defines them.
    enum class NotificationStatus {
        kOpen,             // Not acted on yet.
        kDismissed,        // Dismissed by the user, on the desktop or through the API.
        kExpired,          // Its popup timed out; the desktop may still list it.
        kClosedByApp,      // The app that sent it withdrew it.
        kClosedUndefined,  // Closed for a reason the desktop did not give.
    };

    // Every status, in declaration order.
    const std::vector<NotificationStatus>& all_notification_statuses();
    // "OPEN", "DISMISSED", "EXPIRED", "CLOSED_BY_APP", "CLOSED_UNDEFINED", as the server sends them.
    std::string_view to_string(NotificationStatus status);
    // Accepts those names in any case.
    std::optional<NotificationStatus> status_from_string(std::string_view value);

    // One entry of a notification's status history.
    struct StatusChange {
        NotificationStatus status = NotificationStatus::kOpen;
        std::int64_t changed_at = 0;  // Unix epoch seconds.

        bool operator==(const StatusChange&) const = default;
    };

    // A notification as returned by the server's API.
    struct Notification {
        std::int64_t id = 0;           // Server database id: use it to dismiss.
        std::uint32_t dbus_id = 0;     // Id the desktop notification server assigned.
        std::string app_name;
        std::string summary;
        std::string body;
        std::int64_t created_at = 0;   // Unix epoch seconds.
        NotificationStatus status = NotificationStatus::kOpen;
        std::string app_icon;          // As the app sent it: icon name, absolute path or file:// URI; may be empty.
        std::string desktop_entry;     // The app's .desktop file name without ".desktop"; may be empty.
        std::int64_t updated_at = 0;   // When an update (replaces_id) last changed it; created_at if never.
        std::vector<StatusChange> status_history;  // Newest first.
        std::vector<std::string> urls;  // Files or pages it is about (the x-kde-urls hint), as the app sent them.

        bool operator==(const Notification&) const = default;
    };

    // Which notifications to list (GET /v1/notifications).
    struct NotificationFilter {
        std::vector<NotificationStatus> statuses;    // Any of these; an empty list means all of them.
        std::optional<std::int64_t> created_at_gte;  // If set: created at or after this (Unix seconds).
        std::optional<std::int64_t> created_at_lt;   // If set: created before this.
        std::optional<std::int64_t> updated_at_lt;   // If set: content last set (created or replaced) before this.
        std::optional<std::string> app_name;         // If set: only this app's (exact match).

        bool operator==(const NotificationFilter&) const = default;
    };

    // An app that has sent notifications (GET /v1/apps), with counts of its notifications.
    struct App {
        std::string app_name;
        std::string app_icon;          // As the app last sent it (icon name, path or file:// URI); may be empty.
        std::string desktop_entry;     // Its .desktop file name without ".desktop"; may be empty.
        std::int64_t first_seen_at = 0;  // Unix seconds of its first notification.
        std::int64_t last_seen_at = 0;   // Of its latest one.
        std::uint64_t total = 0;       // Its notifications stored now (0 once its history is cleared).
        std::uint64_t open = 0;        // Of those, OPEN.
        std::uint64_t expired = 0;     // Of those, EXPIRED.

        bool operator==(const App&) const = default;
    };

    // One page of a listing.
    struct NotificationPage {
        std::vector<Notification> notifications;  // Newest first.
        std::uint64_t total = 0;                  // How many the filter matches, in all pages.

        bool operator==(const NotificationPage&) const = default;
    };

    // One entry of a batch status update (PATCH /v1/notifications).
    struct StatusUpdate {
        std::int64_t notification_id = 0;
        NotificationStatus status = NotificationStatus::kOpen;
        // If set: the updated_at the client showed. If the notification was replaced since, the
        // server changes nothing in the batch (HTTP 409).
        std::optional<std::int64_t> updated_at;

        bool operator==(const StatusUpdate&) const = default;
    };

    // Response of GET /v1/ping.
    struct ServerInfo {
        std::string status;
        std::string version;

        bool operator==(const ServerInfo&) const = default;
    };

    // Success value for calls that return nothing.
    struct Empty {
        bool operator==(const Empty&) const = default;
    };

    enum class ErrorKind {
        kNoSocketPath,    // The socket path could not be determined (e.g. XDG_RUNTIME_DIR unset).
        kConnection,      // Could not reach the server (not running, socket missing, timeout).
        kServer,          // The server answered with an HTTP error; see http_status and message.
        kProtocol,        // The server answered, but not with what the API promises.
    };

    std::string_view to_string(ErrorKind kind);

    struct Error {
        ErrorKind kind;
        int http_status;      // The HTTP status for kServer and kProtocol; 0 otherwise.
        std::string message;  // Human-readable; for kServer, the server's own error message.

        bool operator==(const Error&) const = default;
    };

}
