#include "notification_center/notification.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

// File-local helpers (internal linkage).
namespace {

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
    std::int64_t clamp_to_int64(std::uint64_t value) {
        return static_cast<std::int64_t>(std::min<std::uint64_t>(value, std::numeric_limits<std::int64_t>::max()));
    }

    std::string column_text(sqlite3_stmt* stmt, int column) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, column));
        return text ? std::string(text, sqlite3_column_bytes(stmt, column)) : std::string();
    }

    std::int64_t now_epoch_seconds() {
        return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    std::string status_text(nc::NotificationStatus status) {
        return std::string(nc::to_string(status));
    }

    nc::NotificationStatus status_column(sqlite3_stmt* stmt, int column) {
        // The CHECK constraint keeps other values out.
        return nc::status_from_string(column_text(stmt, column)).value_or(nc::NotificationStatus::kOpen);
    }

    // "?3, ?4, ?5" for count placeholders starting at ?first, with the statuses appended to params.
    std::string status_placeholders(const std::vector<nc::NotificationStatus>& statuses, std::size_t first,
                                    nc::SqliteParams& params) {
        std::string placeholders;
        for (std::size_t i = 0; i < statuses.size(); ++i) {
            placeholders += (i == 0 ? "?" : ", ?") + std::to_string(first + i);
            params.emplace_back(status_text(statuses[i]));
        }
        return placeholders;
    }

    // The WHERE condition for a filter; appends its parameters to params (numbered after those
    // already there).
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

    // Inside a transaction: sets the unread notifications matching condition (with params) to
    // DISMISSED, with history, and reports which were OPEN.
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

    // Inside a transaction: adds the notification's app to the apps table, or updates its entry.
    // An empty icon or desktop entry keeps the one stored (not every notification sends them).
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

    // Commits, or throws if the transaction itself (BEGIN/COMMIT) failed.
    void commit_or_throw(cgrapht::Result<bool, nc::SqliteError>&& result, std::string_view operation) {
        value_or_throw(std::move(result), operation);
    }

    // The notification columns, in the order notification_from_row reads them.
    constexpr const char* kNotificationColumns =
        "id, bus_id, sender_id, serial, server_name, dbus_id, app_name, replaces_id, app_icon, summary, body, "
        "actions, hints, expire_timeout, created_at, updated_at, status";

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

    // Hints must be a JSON object; anything else is stored as {}.
    std::string hints_json(const nc::Notification& notification) {
        const nlohmann::json hints = nlohmann::json::parse(notification.hints, nullptr, false);
        return hints.is_object() ? hints.dump() : std::string("{}");
    }

    // Inside a transaction: adds the notification as OPEN, with history, and its app. Returns its id.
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

    // FNV-1a, folded to 32 bits, of what makes two portal notifications the same one. Written out
    // because stored ids must not change with the standard library, as std::hash may.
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

}  // namespace

const std::vector<nc::NotificationStatus>& nc::all_notification_statuses() {
    static const std::vector<nc::NotificationStatus> statuses = {
        nc::NotificationStatus::kOpen,
        nc::NotificationStatus::kDismissed,
        nc::NotificationStatus::kExpired,
        nc::NotificationStatus::kClosedByApp,
        nc::NotificationStatus::kClosedUndefined,
    };
    return statuses;
}

std::string_view nc::to_string(nc::NotificationStatus status) {
    switch (status) {
        case nc::NotificationStatus::kOpen:
            return "OPEN";
        case nc::NotificationStatus::kDismissed:
            return "DISMISSED";
        case nc::NotificationStatus::kExpired:
            return "EXPIRED";
        case nc::NotificationStatus::kClosedByApp:
            return "CLOSED_BY_APP";
        case nc::NotificationStatus::kClosedUndefined:
            return "CLOSED_UNDEFINED";
    }
    return "UNKNOWN";
}

std::optional<nc::NotificationStatus> nc::status_from_string(std::string_view value) {
    for (const nc::NotificationStatus status : nc::all_notification_statuses()) {
        if (value == nc::to_string(status)) {
            return status;
        }
    }
    return std::nullopt;
}

// Close reasons from the Desktop Notifications spec.
nc::NotificationStatus nc::status_for_close_reason(std::uint32_t reason) {
    switch (reason) {
        case 1:
            return nc::NotificationStatus::kExpired;
        case 2:
            return nc::NotificationStatus::kDismissed;
        case 3:
            return nc::NotificationStatus::kClosedByApp;
        default:
            return nc::NotificationStatus::kClosedUndefined;
    }
}

std::string nc::string_hint(const nc::Notification& notification, std::string_view key) {
    const nlohmann::json hints = nlohmann::json::parse(notification.hints, nullptr, false);
    if (!hints.is_object()) {
        return "";
    }
    const auto it = hints.find(std::string(key));
    return it != hints.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::string nc::effective_icon(const nc::Notification& notification) {
    for (const std::string_view key : {"image-path", "image_path"}) {  // image_path: the deprecated spelling.
        std::string path = nc::string_hint(notification, key);
        if (!path.empty()) {
            return path;
        }
    }
    return notification.app_icon;
}

const std::string& nc::notifications_schema() {
    static const std::string schema = R"sql(
        CREATE TABLE IF NOT EXISTS notifications (
            id         INTEGER PRIMARY KEY AUTOINCREMENT,
            dbus_id    INTEGER NOT NULL,
            app_name   TEXT    NOT NULL,
            summary    TEXT    NOT NULL,
            body       TEXT    NOT NULL,
            created_at INTEGER NOT NULL,
            status     TEXT    NOT NULL CHECK (status IN ('OPEN', 'DISMISSED'))
        );
        CREATE INDEX IF NOT EXISTS idx_notifications_status_created
            ON notifications (status, created_at DESC, id DESC);
    )sql";
    return schema;
}

// Each entry takes the tables from version i to i + 1 (version 0 is notifications_schema()).
// Append new migrations; never edit or reorder applied ones.
void nc::upgrade_notifications_schema(nc::SqliteWrapper& db) {
    static const std::vector<std::string> migrations = {
        // 1: what the app sent to identify itself, for showing its icon.
        R"sql(
            ALTER TABLE notifications ADD COLUMN app_icon      TEXT NOT NULL DEFAULT '';
            ALTER TABLE notifications ADD COLUMN desktop_entry TEXT NOT NULL DEFAULT '';
        )sql",

        // 2: every Notify argument; identity (bus_id, sender_id, serial) as the primary key; the
        // close statuses; status history. SQLite cannot change a primary key in place, so the
        // table is rebuilt. Rows from before have no D-Bus identity: they get placeholder values
        // ("migrated"), which no close or replacement can match.
        R"sql(
            CREATE TABLE notifications_v2 (
                id             INTEGER NOT NULL UNIQUE,
                bus_id         TEXT    NOT NULL,
                sender_id      TEXT    NOT NULL,
                serial         INTEGER NOT NULL,
                server_name    TEXT    NOT NULL,
                dbus_id        INTEGER NOT NULL,
                app_name       TEXT    NOT NULL,
                replaces_id    INTEGER NOT NULL,
                app_icon       TEXT    NOT NULL,
                summary        TEXT    NOT NULL,
                body           TEXT    NOT NULL,
                actions        TEXT    NOT NULL,
                hints          TEXT    NOT NULL,
                expire_timeout INTEGER NOT NULL,
                created_at     INTEGER NOT NULL,
                updated_at     INTEGER NOT NULL,
                status         TEXT    NOT NULL
                    CHECK (status IN ('OPEN', 'DISMISSED', 'EXPIRED', 'CLOSED_BY_APP', 'CLOSED_UNDEFINED')),
                PRIMARY KEY (bus_id, sender_id, serial),
                UNIQUE (bus_id, server_name, dbus_id)
            );
            INSERT INTO notifications_v2
                SELECT id, 'migrated', 'migrated', id, 'migrated:' || id, dbus_id, app_name, 0, app_icon,
                       summary, body, '[]',
                       CASE WHEN desktop_entry <> '' THEN json_object('desktop-entry', desktop_entry) ELSE '{}' END,
                       -1, created_at, created_at, status
                FROM notifications;
            DROP TABLE notifications;
            ALTER TABLE notifications_v2 RENAME TO notifications;
            CREATE INDEX idx_notifications_status_created ON notifications (status, created_at DESC, id DESC);
            CREATE INDEX idx_notifications_created ON notifications (created_at DESC, id DESC);

            CREATE TABLE status_history (
                id              INTEGER PRIMARY KEY AUTOINCREMENT,
                notification_id INTEGER NOT NULL REFERENCES notifications (id),
                status          TEXT    NOT NULL
                    CHECK (status IN ('OPEN', 'DISMISSED', 'EXPIRED', 'CLOSED_BY_APP', 'CLOSED_UNDEFINED')),
                changed_at      INTEGER NOT NULL
            );
            CREATE INDEX idx_status_history_notification ON status_history (notification_id, id DESC);
            -- Old rows: opened when created; when a dismissal happened was not recorded.
            INSERT INTO status_history (notification_id, status, changed_at)
                SELECT id, 'OPEN', created_at FROM notifications;
            INSERT INTO status_history (notification_id, status, changed_at)
                SELECT id, status, created_at FROM notifications WHERE status <> 'OPEN';
        )sql",

        // 3: the apps that sent notifications, with their icon, kept up to date on every Notify;
        // filled in from the notifications already stored (each app's latest non-empty icon and
        // desktop entry). An index for listing one app's notifications.
        R"sql(
            CREATE TABLE apps (
                app_name      TEXT    NOT NULL PRIMARY KEY,
                app_icon      TEXT    NOT NULL,
                desktop_entry TEXT    NOT NULL,
                first_seen_at INTEGER NOT NULL,
                last_seen_at  INTEGER NOT NULL
            );
            INSERT INTO apps (app_name, app_icon, desktop_entry, first_seen_at, last_seen_at)
                SELECT n.app_name,
                       COALESCE((SELECT i.app_icon FROM notifications i
                                 WHERE i.app_name = n.app_name AND i.app_icon <> ''
                                 ORDER BY i.updated_at DESC, i.id DESC LIMIT 1), ''),
                       COALESCE((SELECT json_extract(d.hints, '$."desktop-entry"') FROM notifications d
                                 WHERE d.app_name = n.app_name
                                   AND json_type(d.hints, '$."desktop-entry"') = 'text'
                                   AND json_extract(d.hints, '$."desktop-entry"') <> ''
                                 ORDER BY d.updated_at DESC, d.id DESC LIMIT 1), ''),
                       MIN(n.created_at), MAX(n.updated_at)
                FROM notifications n
                GROUP BY n.app_name;
            CREATE INDEX idx_notifications_app_created ON notifications (app_name, created_at DESC, id DESC);
        )sql",
    };

    const auto versions = value_or_throw(
        db.query<std::int64_t>("PRAGMA user_version",
                               [](nc::Statement& stmt) { return sqlite3_column_int64(stmt.get(), 0); }, {}),
        "reading the schema version");
    const std::int64_t current = versions.empty() ? 0 : versions.front();

    for (std::int64_t version = current; version < static_cast<std::int64_t>(migrations.size()); ++version) {
        // One transaction per migration, together with the version bump.
        const std::string script = "BEGIN;\n" + migrations[static_cast<std::size_t>(version)] +
                                   "\nPRAGMA user_version = " + std::to_string(version + 1) + ";\nCOMMIT;";
        const auto applied = db.update(script, {});
        if (!applied.is_ok()) {
            db.update("ROLLBACK", {});  // Fails harmlessly if nothing is open.
            throw std::runtime_error("schema migration to version " + std::to_string(version + 1) +
                                     " failed: " + std::string(error_name(applied.get_error())));
        }
    }
}

nc::NotificationRepository::NotificationRepository(nc::SqliteWrapper& db) : db_(db) {}

nc::RecordResult nc::NotificationRepository::record_notification(const nc::Notification& notification) {
    nc::RecordResult result;
    const auto id_of = [](nc::Statement& stmt) {
        return std::make_pair(sqlite3_column_int64(stmt.get(), 0), status_column(stmt.get(), 1));
    };
    commit_or_throw(db_.transaction([&] {
        const auto existing = value_or_throw(
            db_.query<std::pair<std::int64_t, nc::NotificationStatus>>(
                "SELECT id, status FROM notifications WHERE bus_id = ?1 AND server_name = ?2 AND dbus_id = ?3", id_of,
                {notification.bus_id, notification.server_name, static_cast<std::int64_t>(notification.dbus_id)}),
            "record_notification lookup");

        if (!existing.empty()) {
            // Same dbus_id from the same server: the app replaced this notification.
            const auto [id, status] = existing.front();
            value_or_throw(
                db_.update(R"sql(
                UPDATE notifications SET
                    app_name = ?2, replaces_id = ?3, app_icon = ?4, summary = ?5, body = ?6, actions = ?7,
                    hints = ?8, expire_timeout = ?9, updated_at = ?10, status = 'OPEN'
                WHERE id = ?1
            )sql",
                           {id, notification.app_name, static_cast<std::int64_t>(notification.replaces_id),
                            notification.app_icon, notification.summary, notification.body, actions_json(notification),
                            hints_json(notification), static_cast<std::int64_t>(notification.expire_timeout),
                            notification.created_at}),
                "record_notification replace");
            if (status != nc::NotificationStatus::kOpen) {
                add_history(db_, id, nc::NotificationStatus::kOpen, notification.created_at);
            }
            upsert_app(db_, notification);
            result = {id, true};
            return true;
        }

        result = {insert_notification(db_, notification, notification.server_name, notification.dbus_id), false};
        return true;
    }),
                    "record_notification");
    return result;
}

nc::RecordResult nc::NotificationRepository::record_portal_notification(const nc::Notification& notification) {
    const std::int64_t dbus_id = content_id(notification);
    nc::RecordResult result;
    commit_or_throw(db_.transaction([&] {
        // The content is compared too, in case two contents have the same hash.
        const auto replaced = value_or_throw(
            db_.query<std::int64_t>(
                R"sql(
            UPDATE notifications SET
                replaces_id = ?6, app_icon = ?7, actions = ?8, hints = ?9, expire_timeout = ?10,
                created_at = ?11, updated_at = ?11
            WHERE id = (SELECT MAX(id) FROM notifications
                        WHERE status = 'OPEN' AND server_name = ?1 AND dbus_id = ?2
                          AND app_name = ?3 AND summary = ?4 AND body = ?5)
            RETURNING id
        )sql",
                [](nc::Statement& stmt) { return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)); },
                {std::string(nc::kPortalServerName), dbus_id, notification.app_name, notification.summary,
                 notification.body, static_cast<std::int64_t>(notification.replaces_id), notification.app_icon,
                 actions_json(notification), hints_json(notification),
                 static_cast<std::int64_t>(notification.expire_timeout), notification.created_at}),
            "record_portal_notification replace");
        if (!replaced.empty()) {
            upsert_app(db_, notification);
            result = {replaced.front(), true};
            return true;
        }

        // The key (bus_id, server_name, dbus_id) must be unique, and an earlier notification with this
        // content that is no longer OPEN may hold it. It gives it up for its own negated id, which no
        // hash can equal.
        value_or_throw(
            db_.update("UPDATE notifications SET dbus_id = -id WHERE bus_id = ?1 AND server_name = ?2 AND dbus_id = ?3",
                       {notification.bus_id, std::string(nc::kPortalServerName), dbus_id}),
            "record_portal_notification release");
        result = {insert_notification(db_, notification, nc::kPortalServerName, static_cast<std::uint32_t>(dbus_id)),
                  false};
        return true;
    }),
                    "record_portal_notification");
    return result;
}

std::optional<std::int64_t> nc::NotificationRepository::record_close(const std::string& bus_id,
                                                                     const std::string& server_name,
                                                                     std::uint32_t dbus_id,
                                                                     nc::NotificationStatus status) {
    std::optional<std::int64_t> closed;
    commit_or_throw(db_.transaction([&] {
        const auto ids = value_or_throw(
            db_.query<std::int64_t>(
                R"sql(
            UPDATE notifications SET status = ?1
            WHERE bus_id = ?2 AND server_name = ?3 AND dbus_id = ?4 AND status = 'OPEN'
            RETURNING id
        )sql",
                [](nc::Statement& stmt) { return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)); },
                {status_text(status), bus_id, server_name, static_cast<std::int64_t>(dbus_id)}),
            "record_close");
        if (!ids.empty()) {
            closed = ids.front();
            add_history(db_, ids.front(), status, now_epoch_seconds());
        }
        return true;
    }),
                    "record_close");
    return closed;
}

std::optional<nc::Dismissal> nc::NotificationRepository::dismiss(std::int64_t id,
                                                                 std::optional<std::int64_t> updated_at) {
    std::optional<nc::Dismissal> result;
    commit_or_throw(db_.transaction([&] {
        const auto current = value_or_throw(
            db_.query<std::int64_t>(
                "SELECT updated_at FROM notifications WHERE id = ?1",
                [](nc::Statement& stmt) { return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)); },
                {id}),
            "dismiss lookup");
        if (current.empty()) {
            return true;  // No such notification: nullopt.
        }
        if (updated_at && current.front() != *updated_at) {
            result = nc::Dismissal{0, {}, true};  // Replaced since the client saw it.
            return true;
        }
        result = dismiss_where(db_, "id = ?1", {id});
        return true;
    }),
                    "dismiss");
    return result;
}

nc::Dismissal nc::NotificationRepository::dismiss_matching(const nc::NotificationFilter& filter) {
    if (filter.statuses.empty()) {
        return {};
    }
    nc::Dismissal dismissal;
    nc::SqliteParams params;
    const std::string condition = filter_condition(filter, params);
    commit_or_throw(db_.transaction([&] {
        dismissal = dismiss_where(db_, condition, params);
        return true;
    }),
                    "dismiss_matching");
    return dismissal;
}

bool nc::NotificationRepository::update_status(std::int64_t id, nc::NotificationStatus status) {
    bool found = false;
    commit_or_throw(db_.transaction([&] {
        const auto current = value_or_throw(
            db_.query<nc::NotificationStatus>("SELECT status FROM notifications WHERE id = ?1",
                                              [](nc::Statement& stmt) { return status_column(stmt.get(), 0); }, {id}),
            "update_status lookup");
        found = !current.empty();
        if (found && current.front() != status) {
            value_or_throw(db_.update("UPDATE notifications SET status = ?1 WHERE id = ?2", {status_text(status), id}),
                           "update_status");
            add_history(db_, id, status, now_epoch_seconds());
        }
        return true;
    }),
                    "update_status");
    return found;
}

nc::BatchUpdateResult nc::NotificationRepository::batch_update_status(const std::vector<nc::StatusUpdate>& updates) {
    // Last entry wins for a repeated id: with two rows for one id in `u` below, SQLite would pick
    // either. Keep each id's last entry, in first-seen order.
    std::vector<nc::StatusUpdate> unique_updates;
    std::map<std::int64_t, std::size_t> index_of_id;
    for (const nc::StatusUpdate& update : updates) {
        const auto [it, inserted] = index_of_id.emplace(update.notification_id, unique_updates.size());
        if (inserted) {
            unique_updates.push_back(update);
        } else {
            unique_updates[it->second] = update;
        }
    }
    nc::BatchUpdateResult result;
    if (unique_updates.empty()) {
        return result;
    }

    // The entries become a table u, a check finds rows replaced since the client saw them, and
    // if there are none, one UPDATE applies the rest:
    //   WITH u(update_id, new_status, seen_updated_at) AS (VALUES (?1, ?2, ?3), (?4, ?5, ?6), ...)
    //   UPDATE notifications SET status = u.new_status FROM u WHERE ... RETURNING the changed rows
    // RETURNING lists the rows that changed, which then each get a history entry.
    std::string values;
    nc::SqliteParams params;
    for (std::size_t i = 0; i < unique_updates.size(); ++i) {
        values += (i == 0 ? "(?" : ", (?") + std::to_string(3 * i + 1) + ", ?" + std::to_string(3 * i + 2) + ", ?" +
                  std::to_string(3 * i + 3) + ")";
        params.emplace_back(unique_updates[i].notification_id);
        params.emplace_back(status_text(unique_updates[i].status));
        if (unique_updates[i].updated_at) {
            params.emplace_back(*unique_updates[i].updated_at);
        } else {
            params.emplace_back(nullptr);  // No check.
        }
    }
    const std::string with_u = "WITH u(update_id, new_status, seen_updated_at) AS (VALUES " + values + ")\n";
    const auto id_of = [](nc::Statement& stmt) {
        return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0));
    };
    commit_or_throw(db_.transaction([&] {
        result.conflicts = value_or_throw(
            db_.query<std::int64_t>(
                with_u + "SELECT id FROM notifications JOIN u ON notifications.id = u.update_id\n"
                         "WHERE u.seen_updated_at IS NOT NULL AND notifications.updated_at <> u.seen_updated_at\n"
                         "ORDER BY id",
                id_of, params),
            "batch_update_status check");
        if (!result.conflicts.empty()) {
            return false;  // All or nothing: change nothing.
        }
        const auto rows = value_or_throw(
            db_.query<std::pair<std::int64_t, nc::NotificationStatus>>(
                with_u + "UPDATE notifications SET status = u.new_status FROM u\n"
                         "WHERE notifications.id = u.update_id AND notifications.status <> u.new_status\n"
                         "RETURNING id, status",
                [](nc::Statement& stmt) {
                    return std::make_pair(static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)),
                                          status_column(stmt.get(), 1));
                },
                params),
            "batch_update_status");
        const std::int64_t now = now_epoch_seconds();
        for (const auto& [id, status] : rows) {
            add_history(db_, id, status, now);
        }
        result.updated = rows.size();
        return true;
    }),
                    "batch_update_status");
    return result;
}

// Newest first, and each one's history newest first.
std::vector<nc::Notification> nc::NotificationRepository::list_notifications_by_status(
    const std::vector<nc::NotificationStatus>& statuses, std::uint64_t offset, std::uint64_t limit) {
    return list_notifications(nc::NotificationFilter{statuses, std::nullopt, std::nullopt, std::nullopt, std::nullopt},
                              offset, limit);
}

void nc::NotificationRepository::read_consistently(const std::function<void()>& body) {
    commit_or_throw(db_.transaction([&] {
        body();
        return true;
    }),
                    "read_consistently");
}

std::uint64_t nc::NotificationRepository::count_notifications(const nc::NotificationFilter& filter) {
    if (filter.statuses.empty()) {
        return 0;
    }
    nc::SqliteParams params;
    const std::string condition = filter_condition(filter, params);
    const auto counts = value_or_throw(
        db_.query<std::int64_t>(
            "SELECT COUNT(*) FROM notifications WHERE " + condition,
            [](nc::Statement& stmt) { return static_cast<std::int64_t>(sqlite3_column_int64(stmt.get(), 0)); }, params),
        "count_notifications");
    return counts.empty() ? 0 : static_cast<std::uint64_t>(counts.front());
}

std::vector<nc::Notification> nc::NotificationRepository::list_notifications(const nc::NotificationFilter& filter,
                                                                             std::uint64_t offset,
                                                                             std::uint64_t limit) {
    if (filter.statuses.empty()) {
        return {};
    }
    nc::SqliteParams params;
    const std::string condition = filter_condition(filter, params);
    const std::size_t limit_param = params.size() + 1;
    params.emplace_back(clamp_to_int64(limit));
    params.emplace_back(clamp_to_int64(offset));

    // The page of notifications first, then its history joined on: the LIMIT counts notifications,
    // not notification-and-history rows. History is in the order it was written (its id), newest
    // first, which stays right even if the clock jumps.
    const std::string sql = std::string("WITH page AS (\n") + "    SELECT " + kNotificationColumns +
                            " FROM notifications\n" + "    WHERE " + condition + "\n" +
                            "    ORDER BY created_at DESC, id DESC\n" + "    LIMIT ?" + std::to_string(limit_param) +
                            " OFFSET ?" + std::to_string(limit_param + 1) + "\n" + ")\n" +
                            "SELECT page.*, h.status, h.changed_at FROM page\n" +
                            "LEFT JOIN status_history h ON h.notification_id = page.id\n" +
                            "ORDER BY page.created_at DESC, page.id DESC, h.id DESC";

    struct Row {
        nc::Notification notification;
        std::optional<nc::StatusChange> change;
    };
    const auto rows = value_or_throw(db_.query<Row>(
                                         sql,
                                         [](nc::Statement& stmt) {
                                             Row row{notification_from_row(stmt.get()), std::nullopt};
                                             if (sqlite3_column_type(stmt.get(), 17) != SQLITE_NULL) {
                                                 row.change = nc::StatusChange{status_column(stmt.get(), 17),
                                                                               sqlite3_column_int64(stmt.get(), 18)};
                                             }
                                             return row;
                                         },
                                         params),
                                     "list_notifications");

    // Rows of one notification are consecutive: fold them together.
    std::vector<nc::Notification> notifications;
    for (const Row& row : rows) {
        if (notifications.empty() || notifications.back().id != row.notification.id) {
            notifications.push_back(row.notification);
        }
        if (row.change) {
            notifications.back().status_history.push_back(*row.change);
        }
    }
    return notifications;
}

std::uint64_t nc::NotificationRepository::delete_by_status(const std::vector<nc::NotificationStatus>& statuses,
                                                           const std::optional<std::string>& app_name) {
    if (statuses.empty()) {
        return 0;
    }
    nc::SqliteParams params;
    const std::string condition =
        filter_condition(nc::NotificationFilter{statuses, std::nullopt, std::nullopt, std::nullopt, app_name}, params);
    std::uint64_t deleted = 0;
    commit_or_throw(db_.transaction([&] {
        value_or_throw(db_.update("DELETE FROM status_history WHERE notification_id IN "
                                  "(SELECT id FROM notifications WHERE " +
                                      condition + ")",
                                  params),
                       "delete_by_status history");
        deleted =
            value_or_throw(db_.update("DELETE FROM notifications WHERE " + condition, params), "delete_by_status");
        return true;
    }),
                    "delete_by_status");
    return deleted;
}

std::vector<nc::AppSummary> nc::NotificationRepository::list_apps() {
    // NOCASE: "discord" next to "Discord"; then exact order, so the order is stable.
    return value_or_throw(
        db_.query<nc::AppSummary>(R"sql(
        SELECT a.app_name, a.app_icon, a.desktop_entry, a.first_seen_at, a.last_seen_at,
               COUNT(n.id),
               COALESCE(SUM(n.status = 'OPEN'), 0),
               COALESCE(SUM(n.status = 'EXPIRED'), 0)
        FROM apps a
        LEFT JOIN notifications n ON n.app_name = a.app_name
        GROUP BY a.app_name
        ORDER BY a.app_name COLLATE NOCASE, a.app_name
    )sql",
                                  [](nc::Statement& stmt) {
                                      return nc::AppSummary{
                                          column_text(stmt.get(), 0),
                                          column_text(stmt.get(), 1),
                                          column_text(stmt.get(), 2),
                                          sqlite3_column_int64(stmt.get(), 3),
                                          sqlite3_column_int64(stmt.get(), 4),
                                          static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 5)),
                                          static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 6)),
                                          static_cast<std::uint64_t>(sqlite3_column_int64(stmt.get(), 7))};
                                  },
                                  {}),
        "list_apps");
}
