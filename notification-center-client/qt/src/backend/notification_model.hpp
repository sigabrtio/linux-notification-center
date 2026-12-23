#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include <QtQml/qqmlregistration.h>
#include <QAbstractListModel>
#include <QByteArray>
#include <QDate>
#include <QHash>
#include <QString>
#include <QVariant>

#include "notification_center_client/models.hpp"

namespace ncc::app {

    // Which day group a notification from `day` falls in, seen from `today`: "today",
    // "yesterday" or "older". Keys, not labels: QML turns them into translated section titles.
    // Future days (clock skew) count as today.
    QString day_group(const QDate& day, const QDate& today);

    // How a NotificationModel orders and groups its rows. Within a group, newest first.
    enum class Grouping {
        kByDay,         // Today, then Yesterday, then Older.
        kByApp,         // One group per app (by app name); the app with the newest notification first.
        kByDayThenApp,  // Day groups, each split into app groups as with kByApp.
    };

    // A list of notifications for QML, in display order: grouped as its Grouping says.
    //
    // Views draw group headers from the startsDay / startsApp roles, so one flat list (and one
    // Repeater or ListView) shows the whole hierarchy.
    //
    // update() takes the full latest list on every poll and applies only the differences as row
    // inserts, moves, removals and changes, so views keep their scroll position, hover and focus.
    class NotificationModel : public QAbstractListModel {
        Q_OBJECT
        QML_ELEMENT
        QML_UNCREATABLE("Provided by NotificationBackend")

        Q_PROPERTY(int count READ count NOTIFY countChanged)

    private:
        // What a row's group roles say; derived from the row and its neighbours.
        struct RowGroup {
            QString day;
            bool starts_day = false;
            bool starts_app = false;
            bool ends_app = false;
            int app_count = 0;

            bool operator==(const RowGroup&) const = default;
        };

        Grouping grouping;
        std::vector<ncc::Notification> rows;
        QDate today;  // Reference day for the day groups.

        bool by_day() const;
        bool by_app() const;
        // 0 today, 1 yesterday, 2 older; always 0 when not grouping by day.
        int day_rank(const ncc::Notification& notification) const;
        // latest in display order.
        std::vector<ncc::Notification> arranged(const std::vector<ncc::Notification>& latest) const;
        RowGroup group_of(int row) const;
        std::map<std::int64_t, RowGroup> group_snapshot() const;
        // Makes rows equal to target with row removals, moves, inserts and changes. `seen` holds
        // each row's group roles as views last read them; rows apply() inserts or changes are
        // read then, mid-update, so it records those values.
        void apply(const std::vector<ncc::Notification>& target, std::map<std::int64_t, RowGroup>& seen);
        // Tells views about rows whose group roles differ from what they last saw. One row's
        // insert or removal can change its neighbours' roles (who starts a group, its count).
        void announce_group_changes(const std::map<std::int64_t, RowGroup>& seen);

    public:
        enum Role {
            kNotificationIdRole = Qt::UserRole + 1,
            kAppNameRole,
            kSummaryRole,
            kBodyRole,
            kCreatedAtRole,   // QDateTime, local time.
            kGroupRole,       // day_group() of the creation day.
            kIconSourceRole,  // icon_source(): an icon name or file:// URL for Kirigami.Icon.
            kStartsDayRole,   // First row of a day group (only when grouping by day).
            kStartsAppRole,   // First row of an app group (only when grouping by app).
            kAppCountRole,    // How many rows this row's app group has (0 when not grouping by app).
            kEndsAppRole,     // Last row of an app group (only when grouping by app).
            kOpensRole,       // describe() of its click_target(): what clicking it opens.
            kBodyMarkupRole,  // body_markup() of the body: safe StyledText for display.
            kStatusRole,      // Its status in lower case: "open", "expired", "dismissed", "closed_by_app", ...
        };
        Q_ENUM(Role)

        NotificationModel(Grouping grouping, QObject* parent);

        // Un-copyable
        NotificationModel(const NotificationModel&) = delete;
        NotificationModel(NotificationModel&&) = delete;
        NotificationModel& operator=(const NotificationModel&) = delete;

        int rowCount(const QModelIndex& parent) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

        int count() const;
        // The ids of all rows, in display order.
        std::vector<std::int64_t> ids() const;
        // The newest row's creation time; nullopt when empty.
        std::optional<std::int64_t> newest_created_at() const;
        // The updated_at of the row with this id (what the user is shown); nullopt if not listed.
        std::optional<std::int64_t> updated_at_of(std::int64_t id) const;
        // The row with this id; nullptr if not listed. Valid until the model next changes.
        const ncc::Notification* find(std::int64_t id) const;

        // Makes the model hold exactly latest (in any order; the model arranges it).
        void update(const std::vector<ncc::Notification>& latest);

        // Removes the notification with this id; false if there is none.
        bool remove(std::int64_t id);

        // Sets the status of the notification with this id (e.g. dismissed, in a list that keeps
        // dismissed ones); false if there is none.
        bool set_status(std::int64_t id, ncc::NotificationStatus status);

        // Sets the day the day groups are relative to (normally the current date), regrouping
        // rows if it changed. Call it again after midnight.
        void set_today(const QDate& day);

    Q_SIGNALS:
        void countChanged();
    };

}
