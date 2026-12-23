#include "backend/notification_model.hpp"

#include <algorithm>
#include <string>
#include <unordered_set>

#include <QDateTime>
#include <QList>

#include "backend/click_target.hpp"
#include "backend/icon_source.hpp"
#include "backend/markup.hpp"

// File-local helpers (internal linkage).
namespace {

    // 0 for today (or later), 1 for yesterday, 2 for anything older.
    int days_rank(const QDate& day, const QDate& today) {
        const qint64 days_ago = day.daysTo(today);
        if (days_ago <= 0) {
            return 0;
        }
        return days_ago == 1 ? 1 : 2;
    }

    QDate creation_day(const ncc::Notification& notification) {
        return QDateTime::fromSecsSinceEpoch(notification.created_at).date();
    }

    const QList<int>& group_roles() {
        static const QList<int> roles = {
            ncc::app::NotificationModel::kGroupRole,     ncc::app::NotificationModel::kStartsDayRole,
            ncc::app::NotificationModel::kStartsAppRole, ncc::app::NotificationModel::kAppCountRole,
            ncc::app::NotificationModel::kEndsAppRole,
        };
        return roles;
    }

}  // namespace

QString ncc::app::day_group(const QDate& day, const QDate& today) {
    switch (days_rank(day, today)) {
        case 0:
            return QStringLiteral("today");
        case 1:
            return QStringLiteral("yesterday");
        default:
            return QStringLiteral("older");
    }
}

ncc::app::NotificationModel::NotificationModel(ncc::app::Grouping grouping, QObject* parent)
    : QAbstractListModel(parent), grouping(grouping), today(QDate::currentDate()) {}

bool ncc::app::NotificationModel::by_day() const {
    return grouping == ncc::app::Grouping::kByDay || grouping == ncc::app::Grouping::kByDayThenApp;
}

bool ncc::app::NotificationModel::by_app() const {
    return grouping == ncc::app::Grouping::kByApp || grouping == ncc::app::Grouping::kByDayThenApp;
}

int ncc::app::NotificationModel::day_rank(const ncc::Notification& notification) const {
    return by_day() ? days_rank(creation_day(notification), today) : 0;
}

std::vector<ncc::Notification> ncc::app::NotificationModel::arranged(
    const std::vector<ncc::Notification>& latest) const {
    std::vector<ncc::Notification> newest_first = latest;
    std::stable_sort(newest_first.begin(), newest_first.end(),
                     [](const ncc::Notification& a, const ncc::Notification& b) {
                         return a.created_at != b.created_at ? a.created_at > b.created_at : a.id > b.id;
                     });

    std::vector<ncc::Notification> result;
    result.reserve(newest_first.size());
    for (int rank = 0; rank <= 2; ++rank) {
        // App groups in the order their newest notification appears.
        std::vector<std::string> apps;
        std::map<std::string, std::vector<const ncc::Notification*>> members;
        for (const auto& notification : newest_first) {
            if (day_rank(notification) != rank) {
                continue;
            }
            const std::string key = by_app() ? notification.app_name : std::string();
            auto& group = members[key];
            if (group.empty()) {
                apps.push_back(key);
            }
            group.push_back(&notification);
        }
        for (const auto& app : apps) {
            for (const ncc::Notification* notification : members[app]) {
                result.push_back(*notification);
            }
        }
    }
    return result;
}

ncc::app::NotificationModel::RowGroup ncc::app::NotificationModel::group_of(int row) const {
    const auto at = [this](int i) -> const ncc::Notification& { return rows[static_cast<std::size_t>(i)]; };
    const ncc::Notification& notification = at(row);
    const auto same_group = [&](int i) {
        return day_rank(at(i)) == day_rank(notification) && (!by_app() || at(i).app_name == notification.app_name);
    };

    RowGroup group;
    group.day = ncc::app::day_group(creation_day(notification), today);
    const bool new_day = row == 0 || day_rank(at(row - 1)) != day_rank(notification);
    group.starts_day = by_day() && new_day;
    group.starts_app = by_app() && (new_day || at(row - 1).app_name != notification.app_name);
    if (by_app()) {
        int first = row;
        while (first > 0 && same_group(first - 1)) {
            --first;
        }
        int end = row + 1;
        while (end < count() && same_group(end)) {
            ++end;
        }
        group.app_count = end - first;
    }
    group.ends_app = by_app() && (row + 1 == count() || !same_group(row + 1));
    return group;
}

std::map<std::int64_t, ncc::app::NotificationModel::RowGroup> ncc::app::NotificationModel::group_snapshot() const {
    std::map<std::int64_t, RowGroup> snapshot;
    for (int row = 0; row < count(); ++row) {
        snapshot.emplace(rows[static_cast<std::size_t>(row)].id, group_of(row));
    }
    return snapshot;
}

void ncc::app::NotificationModel::apply(const std::vector<ncc::Notification>& target,
                                        std::map<std::int64_t, RowGroup>& seen) {
    // 1. Remove rows that are gone.
    std::unordered_set<std::int64_t> target_ids;
    for (const auto& notification : target) {
        target_ids.insert(notification.id);
    }
    for (int row = count() - 1; row >= 0; --row) {
        if (!target_ids.contains(rows[static_cast<std::size_t>(row)].id)) {
            beginRemoveRows(QModelIndex(), row, row);
            rows.erase(rows.begin() + row);
            endRemoveRows();
        }
    }

    // 2. Walk the target: rows before i are final, so each step only moves a row up or inserts.
    for (std::size_t i = 0; i < target.size(); ++i) {
        const int row = static_cast<int>(i);
        if (i >= rows.size() || rows[i].id != target[i].id) {
            const auto found = std::find_if(rows.begin() + row, rows.end(),
                                            [&](const ncc::Notification& n) { return n.id == target[i].id; });
            if (found == rows.end()) {
                beginInsertRows(QModelIndex(), row, row);
                rows.insert(rows.begin() + row, target[i]);
                endInsertRows();
                seen[target[i].id] = group_of(row);
                continue;
            }
            const int from = static_cast<int>(found - rows.begin());
            beginMoveRows(QModelIndex(), from, from, QModelIndex(), row);
            ncc::Notification moved = std::move(*found);
            rows.erase(found);
            rows.insert(rows.begin() + row, std::move(moved));
            endMoveRows();
        }
        if (rows[i] != target[i]) {
            rows[i] = target[i];
            Q_EMIT dataChanged(index(row), index(row));
            seen[target[i].id] = group_of(row);
        }
    }
}

void ncc::app::NotificationModel::announce_group_changes(const std::map<std::int64_t, RowGroup>& seen) {
    for (int row = 0; row < count(); ++row) {
        const auto old = seen.find(rows[static_cast<std::size_t>(row)].id);
        if (old == seen.end() || old->second != group_of(row)) {
            Q_EMIT dataChanged(index(row), index(row), group_roles());
        }
    }
}

int ncc::app::NotificationModel::rowCount(const QModelIndex& parent) const {
    // A list: only the invisible root has children.
    return parent.isValid() ? 0 : static_cast<int>(rows.size());
}

QVariant ncc::app::NotificationModel::data(const QModelIndex& index, int role) const {
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return {};
    }
    const ncc::Notification& n = rows[static_cast<std::size_t>(index.row())];
    switch (role) {
        case kNotificationIdRole:
            return QVariant::fromValue(static_cast<qint64>(n.id));
        case kAppNameRole:
            return QString::fromStdString(n.app_name);
        case Qt::DisplayRole:
        case kSummaryRole:
            return QString::fromStdString(n.summary);
        case kBodyRole:
            return QString::fromStdString(n.body);
        case kCreatedAtRole:
            return QDateTime::fromSecsSinceEpoch(n.created_at);
        case kIconSourceRole:
            return ncc::app::icon_source(QString::fromStdString(n.app_icon), QString::fromStdString(n.desktop_entry),
                                         QString::fromStdString(n.app_name));
        case kGroupRole:
            return group_of(index.row()).day;
        case kStartsDayRole:
            return group_of(index.row()).starts_day;
        case kStartsAppRole:
            return group_of(index.row()).starts_app;
        case kAppCountRole:
            return group_of(index.row()).app_count;
        case kEndsAppRole:
            return group_of(index.row()).ends_app;
        case kStatusRole: {
            QString status = QString::fromLatin1(ncc::to_string(n.status));
            return status.toLower();
        }
        case kBodyMarkupRole:
            return ncc::app::body_markup(QString::fromStdString(n.body));
        case kOpensRole:
            return ncc::app::describe(ncc::app::click_target(n), QString::fromStdString(n.app_name));
        default:
            return {};
    }
}

QHash<int, QByteArray> ncc::app::NotificationModel::roleNames() const {
    // The names QML delegates use (as required properties).
    return {
        {kNotificationIdRole, "notificationId"},
        {kAppNameRole, "appName"},
        {kSummaryRole, "summary"},
        {kBodyRole, "body"},
        {kCreatedAtRole, "createdAt"},
        {kGroupRole, "group"},
        {kIconSourceRole, "iconSource"},
        {kStartsDayRole, "startsDay"},
        {kStartsAppRole, "startsApp"},
        {kAppCountRole, "appCount"},
        {kEndsAppRole, "endsApp"},
        {kOpensRole, "opens"},
        {kBodyMarkupRole, "bodyMarkup"},
        {kStatusRole, "status"},
    };
}

int ncc::app::NotificationModel::count() const {
    return static_cast<int>(rows.size());
}

std::vector<std::int64_t> ncc::app::NotificationModel::ids() const {
    std::vector<std::int64_t> result;
    result.reserve(rows.size());
    for (const auto& notification : rows) {
        result.push_back(notification.id);
    }
    return result;
}

std::optional<std::int64_t> ncc::app::NotificationModel::newest_created_at() const {
    std::optional<std::int64_t> newest;
    for (const auto& notification : rows) {
        if (!newest || notification.created_at > *newest) {
            newest = notification.created_at;
        }
    }
    return newest;
}

std::optional<std::int64_t> ncc::app::NotificationModel::updated_at_of(std::int64_t id) const {
    for (const auto& notification : rows) {
        if (notification.id == id) {
            return notification.updated_at;
        }
    }
    return std::nullopt;
}

const ncc::Notification* ncc::app::NotificationModel::find(std::int64_t id) const {
    for (const auto& notification : rows) {
        if (notification.id == id) {
            return &notification;
        }
    }
    return nullptr;
}

void ncc::app::NotificationModel::update(const std::vector<ncc::Notification>& latest) {
    const int count_before = count();
    auto seen = group_snapshot();
    apply(arranged(latest), seen);
    announce_group_changes(seen);
    if (count() != count_before) {
        Q_EMIT countChanged();
    }
}

bool ncc::app::NotificationModel::remove(std::int64_t id) {
    const auto it = std::find_if(rows.begin(), rows.end(), [id](const ncc::Notification& n) { return n.id == id; });
    if (it == rows.end()) {
        return false;
    }
    const auto before = group_snapshot();
    const int row = static_cast<int>(it - rows.begin());
    beginRemoveRows(QModelIndex(), row, row);
    rows.erase(it);
    endRemoveRows();
    // The next row may now start a group, and its group's count changed.
    announce_group_changes(before);
    Q_EMIT countChanged();
    return true;
}

bool ncc::app::NotificationModel::set_status(std::int64_t id, ncc::NotificationStatus status) {
    const auto it = std::find_if(rows.begin(), rows.end(), [id](const ncc::Notification& n) { return n.id == id; });
    if (it == rows.end()) {
        return false;
    }
    if (it->status != status) {
        it->status = status;
        const int row = static_cast<int>(it - rows.begin());
        Q_EMIT dataChanged(index(row), index(row), {kStatusRole});
    }
    return true;
}

void ncc::app::NotificationModel::set_today(const QDate& day) {
    if (day == today) {
        return;
    }
    auto seen = group_snapshot();
    today = day;
    // Notifications may change day group, and (when also grouping by app) regroup.
    apply(arranged(rows), seen);
    announce_group_changes(seen);
}
