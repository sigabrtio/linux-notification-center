#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <httplib.h>
#include <systemd/sd-bus.h>

#include "notification_center/sqlite_wrapper.hpp"

namespace nc {

    // Where a notification stands. Stored in the status column (as to_string()), whose CHECK
    // constraint lists exactly these: adding one needs a schema migration (a test checks this).
    enum class NotificationStatus {
        kOpen,             // Not acted on yet.
        kDismissed,        // The user dismissed it: on the desktop (close reason 2) or through the API.
        kExpired,          // Its popup timed out (close reason 1). The desktop may still list it.
        kClosedByApp,      // The app that sent it withdrew it with CloseNotification (close reason 3).
        kClosedUndefined,  // Closed for a reason the notification server did not give (reason 4 or unknown).
    };

    // Every status, in declaration order.
    const std::vector<NotificationStatus>& all_notification_statuses();
    // "OPEN", "DISMISSED", "EXPIRED", "CLOSED_BY_APP", "CLOSED_UNDEFINED".
    std::string_view to_string(NotificationStatus status);
    // Exact (upper case) names only.
    std::optional<NotificationStatus> status_from_string(std::string_view value);
    // The status a NotificationClosed reason leads to.
    NotificationStatus status_for_close_reason(std::uint32_t reason);

    // SQL that creates the notifications table and its index if they do not exist yet, in their
    // first version. Pass it as SqliteWrapper's init_script, then call upgrade_notifications_schema.
    const std::string& notifications_schema();

    // Brings the tables up to the current version, keeping existing rows. Safe to call on every
    // start: the applied version is kept in SQLite's user_version. Throws std::runtime_error if a
    // migration fails (the failed one is rolled back).
    void upgrade_notifications_schema(SqliteWrapper& db);

    // One entry of a notification's status history.
    struct StatusChange {
        NotificationStatus status = NotificationStatus::kOpen;
        std::int64_t changed_at = 0;  // Unix epoch seconds.
    };

    struct Notification {
        std::int64_t id = 0;  // Short local id, for the API. Assigned by the repository.

        // Identity: the Notify call it came from. Unique across sessions, because bus_id is.
        std::string bus_id;        // The session bus's id (org.freedesktop.DBus.GetId): new at every login.
        std::string sender_id;     // Unique bus name of the app that called Notify, e.g. ":1.198".
        std::uint64_t serial = 0;  // That call's message serial (unique per sender connection).

        // Where it was shown. (bus_id, server_name, dbus_id) is also unique: NotificationClosed and
        // replacements (replaces_id) name a notification by dbus_id, from that server.
        std::string server_name;    // Unique bus name of the notification server that replied.
        std::uint32_t dbus_id = 0;  // Id that server assigned.

        // Notify's arguments, as the app sent them.
        std::string app_name;
        std::uint32_t replaces_id = 0;
        std::string app_icon;  // An icon name, an absolute path or a file:// URI; may be empty.
        std::string summary;
        std::string body;
        std::vector<std::string> actions;  // Pairs: action key, then its label.
        std::string hints = "{}";          // JSON object. Byte arrays (e.g. image-data pixels) become {"bytes": size}.
        std::int32_t expire_timeout = -1;  // Milliseconds; -1: the server decides, 0: never.

        std::int64_t created_at = 0;  // Unix epoch seconds of the first Notify.
        std::int64_t updated_at = 0;  // Of the last Notify that replaced its content (created_at if none).
        NotificationStatus status = NotificationStatus::kOpen;
        std::vector<StatusChange> status_history;  // Newest first (in the order recorded). Filled in by list queries.
    };

    // A string hint, e.g. "desktop-entry", or "" if absent or not a string.
    std::string string_hint(const Notification& notification, std::string_view key);
    // The icon to show: the "image-path" hint if sent (the spec ranks it above app_icon, and
    // libnotify sends only that), else app_icon.
    std::string effective_icon(const Notification& notification);

    // One entry of a batch status update.
    struct StatusUpdate {
        std::int64_t notification_id = 0;
        NotificationStatus status = NotificationStatus::kOpen;
        // If set: the updated_at the client saw. The update applies only if the notification's
        // content has not been replaced since (its updated_at is still this).
        std::optional<std::int64_t> updated_at;
    };

    // What batch_update_status did.
    struct BatchUpdateResult {
        std::uint64_t updated = 0;            // How many changed status.
        std::vector<std::int64_t> conflicts;  // Ids replaced since the client saw them. If any, nothing changed.
    };

    // Which notifications a listing or count covers.
    struct NotificationFilter {
        std::vector<NotificationStatus> statuses;    // Any of these. An empty list matches nothing.
        std::optional<std::int64_t> created_at_gte;  // If set: created_at >= this (Unix seconds).
        std::optional<std::int64_t> created_at_lt;   // If set: created_at < this.
        std::optional<std::int64_t> updated_at_lt;   // If set: updated_at < this (leaves out ones replaced since).
        std::optional<std::string> app_name;         // If set: only this app's (exact match).
    };

    // An app that has sent notifications (the apps table), with counts of its notifications.
    struct AppSummary {
        std::string app_name;       // As the app sends it (Notify's app_name); the key.
        std::string app_icon;       // Notify's app_icon from its latest notification that had one; may be empty.
        std::string desktop_entry;  // The "desktop-entry" hint from its latest notification that had one; may be empty.
        std::int64_t first_seen_at = 0;  // Unix seconds of its first notification.
        std::int64_t last_seen_at = 0;   // Of its latest notification (or replacement).
        std::uint64_t total = 0;         // Its notifications stored now (none once its history is cleared).
        std::uint64_t open = 0;          // Of those, OPEN.
        std::uint64_t expired = 0;       // Of those, EXPIRED.
    };

    // Where a notification was shown on the desktop: what it takes to close its popup.
    struct ShownNotification {
        std::string bus_id;
        std::string server_name;
        std::uint32_t dbus_id = 0;

        bool operator==(const ShownNotification&) const = default;
    };

    // What a dismissal did.
    struct Dismissal {
        std::uint64_t dismissed = 0;               // How many notifications became DISMISSED.
        std::vector<ShownNotification> were_open;  // Those that were OPEN: their popups may still show.
        bool conflict = false;                     // dismiss(id, updated_at): replaced since; nothing changed.
    };

    // What record_notification did.
    struct RecordResult {
        std::int64_t id = 0;    // The notification's local id.
        bool replaced = false;  // True: it updated an existing notification (same dbus_id from the same server).
    };

    // server_name of notifications from the desktop portal. The portal reports neither ids nor closes,
    // so these have a dbus_id made here (see record_portal_notification), which means nothing to the
    // desktop: no NotificationClosed matches it, and NotificationCloser skips it.
    inline constexpr const char* kPortalServerName = "portal";

    // Every status change also adds a status_history row, in the same transaction.
    class NotificationRepository {
    public:
        // Does not own db: it must outlive this repository, and must already have the current
        // tables (upgrade_notifications_schema). All methods throw std::runtime_error if a
        // database call fails; each method is one transaction.
        explicit NotificationRepository(SqliteWrapper& db);

        // Records a notification the notification server accepted (id, status and history are
        // ignored). If (bus_id, server_name, dbus_id) is new, inserts it as OPEN. Otherwise the app
        // replaced that notification (replaces_id): its content and updated_at are overwritten,
        // keeping its id, identity and created_at, and it becomes OPEN again if it was not.
        // Either way its app is added to the apps table, or its entry updated (icon, last seen).
        RecordResult record_notification(const Notification& notification) const;

        // Records a notification sent through the desktop portal (server_name, dbus_id, id, status and
        // history are ignored). Its dbus_id is a hash of its content: app_name, summary and body. If
        // one with that content is still OPEN, from this login or an earlier one, the new one replaces
        // it: everything but its id and identity is overwritten, created_at included, so it moves up as
        // the latest. One that is no longer OPEN stays as it is, and the new one is added next to it.
        RecordResult record_portal_notification(const Notification& notification) const;

        // Records a NotificationClosed: sets the status of the notification (bus_id, server_name,
        // dbus_id), but only if it is OPEN, so a close does not undo a status set earlier (e.g. a
        // dismissal in the app before the popup timed out). Returns its id, or nullopt if no OPEN
        // notification matched.
        std::optional<std::int64_t> record_close(const std::string& bus_id, const std::string& server_name,
                                                 std::uint32_t dbus_id, NotificationStatus status) const;

        // Dismisses one notification: if it is unread (OPEN or EXPIRED) it becomes DISMISSED;
        // otherwise nothing changes. With updated_at (what the client saw), a notification whose
        // content was replaced since is left alone and the result has conflict set. nullopt if
        // there is no notification with this id.
        std::optional<Dismissal> dismiss(std::int64_t id, std::optional<std::int64_t> updated_at) const;

        // Dismisses every unread notification the filter matches, in one transaction. Statuses in
        // the filter other than OPEN and EXPIRED match nothing: handled notifications stay as
        // they are.
        Dismissal dismiss_matching(const NotificationFilter& filter) const;

        // Returns false if there is no notification with this id. Setting the status it already
        // has changes nothing (and adds no history).
        bool update_status(std::int64_t id, NotificationStatus status) const;

        // Sets each listed notification to its status, all or nothing. Unknown ids are ignored;
        // for an id listed twice, the last entry wins. If any entry's updated_at no longer
        // matches, nothing changes and those ids are returned as conflicts.
        BatchUpdateResult batch_update_status(const std::vector<StatusUpdate>& updates) const;

        // The notifications the filter matches, newest first (created_at, then id), each with its
        // status history.
        std::vector<Notification> list_notifications(const NotificationFilter& filter, std::uint64_t offset,
                                                     std::uint64_t limit) const;

        // How many notifications the filter matches (all of them, not one page).
        std::uint64_t count_notifications(const NotificationFilter& filter) const;

        // Runs body, which calls this repository's reads, in one transaction: its reads all see
        // the same state, even while the listener writes (it waits until body is done).
        void read_consistently(const std::function<void()>& body) const;

        // list_notifications with no date bounds.
        std::vector<Notification> list_notifications_by_status(const std::vector<NotificationStatus>& statuses,
                                                               std::uint64_t offset, std::uint64_t limit);

        // Deletes every notification with any of these statuses (only app_name's, if set), and
        // their history. Returns how many notifications were deleted. The apps table keeps the app.
        std::uint64_t delete_by_status(const std::vector<NotificationStatus>& statuses,
                                       const std::optional<std::string>& app_name) const;

        // Every app in the apps table, in alphabetical order (case-insensitive), with counts of
        // its notifications.
        std::vector<AppSummary> list_apps() const;

    private:
        SqliteWrapper& db_;
    };
}
